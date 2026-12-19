"""Fails on a UI class that drives views without being one (CLAUDE.md, "UI classes are views"; docs/component-ownership-audit.md).
Ported from curvy's tools/checkViewOwnership.py (2026-12-18); curvy's "layers" rule is left out (this repo has no layer folders).

A class under the checked folders that keeps a view as a member (a pointer, a reference or a unique_ptr to a type derived from newui::View, also
inside a container member or a nested struct) must itself derive from a view, or from newui::Controller (controllers are owned by their
frame), or carry a marker on the line directly above it naming why it may, with a reason after a colon (refused without one):
    // @ui role=dialog | session | builder | painter | tool: <why this class may hold views>
(tool: part of a tool, handling its input and drawing its overlay on the canvas.)
Which types are views is worked out from the headers: every class that derives, directly or not, from newui's View.

Also refused, with no marker to exempt them:
- a class that is not a view or a controller keeping a Frame (a pointer or a reference) or a newui::Connections member;
- a class whose members are all static (make them free functions, or members of the class that uses them);
- a class named *Model that does not derive from newui::Model.

It reads headers and sources alike (the classes in a .cpp are judged by the rules above too):
- owned:   a newui::Component (a view, controller, model, frame ...) in std::unique_ptr / shared_ptr, made with make_unique /
           make_shared, or held by value as a data member: it gets an owner (addChild, createOwned) and others keep a plain pointer.
           A clashing name resolves as the compiler would (KeyMap's own Binding is not newui's Binding).
- events:  a std::function member of a Component: an event is a newui::Delegate (a query Delegate when it asks for a value:
           the result is its last parameter, a reference), so listeners subscribe with connect and are dropped when either side goes.
- lambdas: a lambda capturing this (or [&] / [=]) stored in another object's onX, or in any member that is a std::function data
           member of a Component class (newui's or ours): nothing removes it when this is freed. A std::function field of a
           plain struct (a command's run, a tool option's get/set) is plain data and is not matched.
- deletes: a hand `delete x;` in the checked folders: a Component is freed with free(), anything else lives in a unique_ptr or a
           RAII class (CLAUDE.md, Conventions), so a raw delete is never the right shape.
- text:    a byte-by-byte std::string <-> std::wstring copy, or a local widen / narrow helper: use newui's utf8ToWide / wideToUtf8 (newui/utils.h).
A std::function event also counts through a `using Handler = std::function<...>` alias.
ALLOWED keys for these: the held type (owned), Class::member (events, owned by value), "<file stem>: <expression>" (lambdas, deletes,
text).

    python tools/checkViewOwnership.py             (checks CHECKED, the default folders, under the repo root)
    python tools/checkViewOwnership.py --list      (prints every finding as an ALLOWED dict, to seed or review the list)
    python tools/checkViewOwnership.py --self-test
    python tools/checkViewOwnership.py --hook      (Claude Code PostToolUse hook: checks the tree after an edit, reports on stderr)

What is not fixed yet is in ALLOWED (docs/component-ownership-audit.md says which plan fixes it); the list only ever shrinks. An
entry that no longer breaks its rule is an error too, so the list cannot go stale.
"""
import argparse
import os
import re
import sys

# Seeded 2026-12-18 with every finding (docs/component-ownership-audit.md says which plan fixes each); only ever shrinks.
ALLOWED = {
    "views": {
        'ClaudeLogView',
        'ClaudePanel',
        'ColorEditorDialog',
        'ComponentEditor',
        'CppEditor',
        'DebugAttachDialog',
        'DebugLaunchDialog',
        'DebugPanels',
        'DesignerEditor',
        'EditorStatusBar',
        'FindReplaceController',
        'GradientEditorDialog',
        'GridTracksEditorDialog',
        'HighlightController',
        'LaunchSettingsDialog',
        'MenuDesigner',
        'NativeEditor',
        'NativeToolWindow',
        'NewControllerDialog',
        'OptionsDialog',
        'ProjectExplorer',
        'SelectionOverlay',
        'ViewDesignerModel',
    },
    "frame": set(),
    "static": {
        'AutomationHook',
        'DelegateChips',
        'DesignerClipboard',
        'IncludeGraphPopup',
        'IncludeManager',
        'IssuesPopup',
        'McpPolicy',
        'NativeToolWindowManager',
        'OptionsCatalog',
        'PathTouchLog',
        'ToolboxRegistry',
        'ViewStyleRegistry',
        'VsAutomation',
    },
    "model": {
        'FontsModel',
    },
    "owned": {
        'BreakpointTableModel',
        'DesignerEditor::documentController_',
        'DesignerEditor::viewDesignerController_',
        'DirectoryTreeModel',
        'DocumentOutlineController',
        'DocumentOutlineModel',
        'ExplorerTreeModel',
        'ListModel',
        'MenuItem',
        'Model',
        'PropertiesModel',
        'RootView',
        'StackTableModel',
        'StringListModel',
        'StringTreeModel',
        'SubView',
        'TableModel',
        'TextStyleSheet',
        'TreeModel',
        'VariableTreeModel',
        'ViewDesignerModel',
    },
    "events": {
        'ClaudeController::onAlwaysAllowedChanged',
        'DebugLaunchDialog::browse_',
        'DebuggerController::onAskClaudeWhy',
        'DocumentTabs::activeSourceHandler_',
        'DocumentTabs::changedOnDiskHandler_',
        'DocumentTabs::factory_',
        'DocumentsController::onEditorContextMenu',
        'FontListView::onChanged',
        'IncludeGraphView::onCentre',
        'IncludeGraphView::onOpen',
        'McpController::askObserver_',
        'McpController::askedElsewhere_',
        'McpController::callObserver_',
        'McpController::editObserver_',
        'OptionsDialog::onApplied',
        'PickerRow::onChosen_',
        'PropertiesGrid::afterCommitHandler_',
        'PropertiesGrid::delegateActivatedHandler_',
        'PropertiesGrid::delegateDefaultName_',
        'PropertiesGrid::delegateHint_',
        'PropertiesGrid::delegateJumpHandler_',
        'PropertiesGrid::delegateRemoveHandler_',
        'PropertiesGrid::delegateReuseHandler_',
        'PropertiesGrid::delegateReuseProvider_',
        'PropertiesGrid::delegateWireHandler_',
        'PropertiesGrid::parentCandidatesProvider_',
        'PropertiesGrid::parentChangeRequestedHandler_',
        'TypePickerCell::onSelected_',
        'TypePickerCell::paintPreview_',
        'Workspace::primarySelectionProvider_',
    },
    "lambdas": {
        'ClaudeController: context.documents->onEditorContextMenu',
        'ClaudeController: debugger_.onAskClaudeWhy',
        'ClaudeController: panel_->onApprovalAnswer',
        'ClaudeController: panel_->onCompletionPicked',
        'ClaudeController: panel_->onContinue',
        'ClaudeController: panel_->onContinueInNew',
        'ClaudeController: panel_->onInputChanged',
        'ClaudeController: panel_->onModelPicked',
        'ClaudeController: panel_->onNewConversation',
        'ClaudeController: panel_->onOpenFile',
        'ClaudeController: panel_->onOpenUrl',
        'ClaudeController: panel_->onRemoveChip',
        'ClaudeController: panel_->onSend',
        'ClaudeController: panel_->onShowConversations',
        'ClaudeController: panel_->onShowUsage',
        'ClaudeController: panel_->onStop',
        'ClaudeController: panel_->onTryAgain',
        'ClaudeController: panel_->onUndoTurn',
        'DebuggerController: panels_->onShowSource',
        'IdeWindowController: dialog.onApplied',
        'WorkspaceController: parts_.claude->onAlwaysAllowedChanged',
    },
    "deletes": {
        'BuildController: delete loaded',
        'ClaudeController: delete loaded',
        'ClaudePanel: delete child',
        'ClaudePanel: delete loaded',
        'ColorChoices: delete item',
        'ColorEditorDialog: delete child',
        'DebuggerController: delete loaded',
        'DesignerClipboard: delete view',
        'DesignerEditor: delete child',
        'DesignerEditor: delete created',
        'DesignerEditor: delete probe',
        'DesignerEditor: delete sample',
        'DesignerEditor: delete scratch',
        'DocumentTabs: delete page',
        'FindReplaceController: delete view',
        'GradientEditorDialog: delete child',
        'IncludeGraphPopup: delete popup',
        'IssuesPopup: delete popup',
        'MenuDesigner: delete view',
        'OptionsDialog: delete child',
        'OptionsDialog: delete loaded',
        'OptionsDialog: delete view',
        'ProjectExplorer: delete loadedView',
        'PropertiesGrid: delete liveEditorView_',
        'PropertiesGrid: delete popup',
        'PropertyEditor: delete popup',
    },
    "text": {
        'Settings: narrow',
        'account_usage: s',
        'account_usage: widen()',
        'bridge_main: value',
        'fileapi: narrow()',
        'fileapi: widen()',
        'pipe: narrow()',
        'service: u',
        'session: toWide()',
        'testharness: toWide()',
        'text: narrow()',
        'text: widen()',
    },
}

ROLES = {"dialog", "session", "builder", "painter", "tool"}
CHECKED = ("extension/NativeEditControls", "ide", "src")   # relative to the repo root
SKIPPED = {"Resources", "Properties", "bin", "obj", "Visualizers"}   # folder names never descended into

EVENT = re.compile(r"^(?:mutable\s+)?std::function\s*<.*>\s+(\w+)\s*(?:=.*|\{\})?$")
VALUE = re.compile(r"^(?:mutable\s+)?(?:const\s+)?((?:\w+::)*\w+)\s+(\w+)\s*(?:=.*|\{\})?$")
SMART = re.compile(r"\b(?:std::)?(unique_ptr|shared_ptr|make_unique|make_shared)\s*<\s*(?:const\s+)?((?:\w+::)*\w+)\s*>")
FOREIGN_LAMBDA = re.compile(r"(?<![\w>.])((?!this\b)[A-Za-z_]\w*(?:\(\))?(?:(?:->|\.)[A-Za-z_]\w*(?:\(\))?)*(?:->|\.)([A-Za-z_]\w*))"
                            r"\s*=\s*\[([^\]]*)\]")
DELETE = re.compile(r"(?<![\w.>])delete\s+((?:\w+(?:->|\.))*\w+)\s*;")
FUNCTION_ALIAS = re.compile(r"\busing\s+(\w+)\s*=\s*std::function\s*<")
EVENT_NAME = re.compile(r"on[A-Z]\w*")
BYTEWISE = re.compile(r"std::w?string\s*[({]\s*([A-Za-z_][\w.\->()]*)\.begin\(\)\s*,\s*\1\.end\(\)\s*[)}]")
LOCAL_CONVERSION = re.compile(r"^\s*(?:static\s+|inline\s+)*std::w?string\s+(widen|narrow|narrowText|widenText|toWide|toNarrow)\s*\(")

HEAD = re.compile(r"\b(class|struct)\s+(?:[A-Z_]+\s+)?(\w+)\s*(?:final\s*)?(?::\s*([^{;()]+))?\{")
MARKER = re.compile(r"//\s*@ui\s+role=(\w+)(?:\s*:\s*(.*\S))?")
MEMBER = re.compile(r"(?:\b(?:\w+::)*)(\w+)\s*(?:<[^;{}()]*>)?\s*[*&]\s*(\w+_)\s*(?:=[^;]*)?;")
OWNED = re.compile(r"unique_ptr\s*<\s*(?:\w+::)*(\w+)\s*>\s*(\w+_)")
# A plain struct's fields have bare names (CLAUDE.md), so inside a nested struct any name counts.
FIELD = re.compile(r"(?:\b(?:\w+::)*)(\w+)\s*(?:<[^;{}()]*>)?\s*[*&]\s*(\w+)\s*(?:=[^;]*)?;")
CONTAINER = re.compile(r"\b(?:\w+::)*\w+\s*<(?P<args>[^;{}()]*)>\s*(?P<name>\w+_)\s*(?:=[^;]*|\{[^;]*\})?;")
POINTED = re.compile(r"(?:\w+::)*(\w+)\s*\*|unique_ptr\s*<\s*(?:\w+::)*(\w+)")
CONNECTIONS = re.compile(r"\b(?:\w+::)*Connections\s+(\w+_)\s*(?:\{\s*\})?;")
LABEL = re.compile(r"^(?:public|protected|private)\s*:\s*")


def stripCode(text):
    """Blanks comments and string literals, keeping the length and the line breaks (so offsets and line numbers hold)."""
    def blank(match):
        return re.sub(r"[^\n]", " ", match.group(0))
    return re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', blank, text, flags=re.S)


def matchingBrace(code, open_at):
    depth = 0
    for i in range(open_at, len(code)):
        if code[i] == "{":
            depth += 1
        elif code[i] == "}":
            depth -= 1
            if depth == 0:
                return i
    return len(code) - 1


def bases(text):
    out = []
    if not text:
        return out
    for part in re.sub(r"<[^<>]*>", "", text).split(","):
        words = [w for w in part.replace("::", " ").split() if w not in ("public", "protected", "private", "virtual")]
        if words:
            out.append(words[-1])
    return out


def parse(path, text):
    """The classes of one header: name, bases, line, marker role, and its own members (nested classes' bodies left out)."""
    code = stripCode(text)
    raw_lines = text.splitlines()
    found = []
    for match in HEAD.finditer(code):
        open_at = match.end() - 1
        found.append({"name": match.group(2), "bases": bases(match.group(3)), "start": open_at, "end": matchingBrace(code, open_at),
                      "line": code.count("\n", 0, match.start()) + 1, "file": path})
    for cls in found:
        line = cls["line"]
        above = raw_lines[line - 2] if line >= 2 else ""
        marker = MARKER.search(above)
        cls["role"] = marker.group(1) if marker else None
        cls["reason"] = (marker.group(2) or "").strip() if marker else ""
        cls["own"] = ownBody(code, cls, found)
    for cls in found:
        own = cls["own"]
        cls["members"] = [(m.group(1), m.group(2)) for m in MEMBER.finditer(own)]
        cls["members"] += [(m.group(1), m.group(2)) for m in OWNED.finditer(own)]
        for m in CONTAINER.finditer(own):
            for pointed in POINTED.finditer(m.group("args")):
                cls["members"].append((pointed.group(1) or pointed.group(2), m.group("name") + " (in a container)"))
        for other in found:
            if other is not cls and other["start"] > cls["start"] and other["end"] < cls["end"] and not other["bases"]:
                for m in FIELD.finditer(other["own"]):
                    cls["members"].append((m.group(1), f"{other['name']}::{m.group(2)} (in a nested struct)"))
        cls["connections"] = [m.group(1) for m in CONNECTIONS.finditer(own)]
        cls["staticOnly"] = staticOnly(cls["name"], own)
        cls["events"] = events(code, cls, own)
        cls["values"] = valueMembers(code, cls, own)
    return found


def valueMembers(code, cls, own):
    """(type, name, line) of the class's own data members held by value (no pointer, reference or template); the check keeps the
    ones whose type is a Component."""
    out = []
    for statement in statements(own):
        while LABEL.match(statement):
            statement = LABEL.sub("", statement)
        match = VALUE.match(statement)
        if match:
            full, name = match.group(1), match.group(2)
            kind = full.split("::")[-1]
            where = re.search(r"\b" + re.escape(kind) + r"\s+" + re.escape(name) + r"\b", code[cls["start"]:cls["end"]])
            out.append((full, name, code.count("\n", 0, cls["start"] + (where.start() if where else 0)) + 1))
    return out


def componentType(full, file, newui_components, curvy_components, curvy_by_name):
    """Whether a member type names a Component, resolved as the compiler would for the names that clash: `newui::X` is newui's X; a type
    qualified by anything else (PaletteExtract::Image), or named like a class declared in the same header (KeyMap's own Binding), is
    curvy's; otherwise curvy's class of that name if there is one, else newui's."""
    parts = full.split("::")
    kind = parts[-1]
    if parts[0] == "newui":
        return kind in newui_components
    local = [c for c in curvy_by_name.get(kind, ()) if c["file"] == file]
    if len(parts) > 1 or local or kind in curvy_by_name:
        return kind in curvy_components
    return kind in newui_components


def events(code, cls, own):
    """(name, line) of the class's own std::function data members (parameters, return types and nested classes left out)."""
    out = []
    for statement in statements(own):
        while LABEL.match(statement):
            statement = LABEL.sub("", statement)
        match = EVENT.match(statement)
        if match:
            name = match.group(1)
            where = re.search(r"std::function\s*<[^;]*?>\s+" + re.escape(name) + r"\b", code[cls["start"]:cls["end"]])
            out.append((name, code.count("\n", 0, cls["start"] + (where.start() if where else 0)) + 1))
    return out


def scan(path, text, layer, callbacks=frozenset()):
    """The source-level findings of one header or source file: (rule, key, line, message); `layer` is unused here. `callbacks`: the names of the std::function
    data members of Component classes; a lambda stored in one is reported as an onX is."""
    code = stripCode(text)
    stem = os.path.splitext(os.path.basename(path))[0]
    raw = text.splitlines()
    out = []
    for n, line in enumerate(code.splitlines(), 1):
        for match in SMART.finditer(line):
            out.append(("owned?", match.group(2).split("::")[-1], n, match.group(1)))
        for match in FOREIGN_LAMBDA.finditer(line):
            if not EVENT_NAME.fullmatch(match.group(2)) and match.group(2) not in callbacks:
                continue
            if re.search(r"\bthis\b|^\s*[&=]", match.group(3)):
                out.append(("lambdas", f"{stem}: {match.group(1)}", n,
                            f"`{match.group(1)} = [{match.group(3).strip()}]` stores a lambda that can outlive what it captures: make "
                            f"{match.group(2)} a newui::Delegate and subscribe with connect"))
        for match in DELETE.finditer(line):
            out.append(("deletes", f"{stem}: delete {match.group(1)}", n,
                        f"`delete {match.group(1)}` by hand: free() a Component (it detaches and frees what it owns), keep anything else "
                        f"in a unique_ptr or a RAII class"))
        for match in BYTEWISE.finditer(line):
            out.append(("text", f"{stem}: {match.group(1)}", n,
                        f"byte-by-byte string conversion of `{match.group(1)}` garbles non-ASCII text: use utf8ToWide / wideToUtf8 "
                        f"(newui/utils.h)"))
        match = LOCAL_CONVERSION.match(line)
        if match and not line.rstrip().endswith(";") and not re.search(r"utf8ToWide|wideToUtf8", "\n".join(code.splitlines()[n - 1:n + 4])):
            out.append(("text", f"{stem}: {match.group(1)}()", n,
                        f"local `{match.group(1)}` helper: use utf8ToWide / wideToUtf8 (newui/utils.h)"))
    return out


def ownBody(code, cls, found):
    """The class's body with the bodies of the classes nested in it blanked."""
    body = list(code[cls["start"] + 1:cls["end"]])
    for other in found:
        if other is not cls and other["start"] > cls["start"] and other["end"] < cls["end"]:
            for i in range(other["start"] - cls["start"] - 1, other["end"] - cls["start"]):
                if 0 <= i < len(body):
                    body[i] = " "
    return "".join(body)


def statements(own):
    """The top-level declarations of a class body: split at ';' and after a '{...}' block (an inline function body)."""
    out = []
    current = []
    depth = 0
    for ch in own:
        if depth == 0 and ch == ";":
            out.append("".join(current))
            current = []
            continue
        if ch == "{":
            if depth == 0:
                out.append("".join(current) + "{}")
                current = []
            depth += 1
            continue
        if ch == "}":
            depth -= 1
            continue
        if depth == 0:
            current.append(ch)
    out.append("".join(current))
    return [s for s in (" ".join(t.split()) for t in out) if s]


def staticOnly(name, own):
    """True when every declaration is static (constructors that are deleted or defaulted aside), and there is a static function."""
    functions = 0
    for statement in statements(own):
        statement = LABEL.sub("", statement)
        while LABEL.match(statement):
            statement = LABEL.sub("", statement)
        statement = re.sub(r"^template\s*<[^>]*>\s*", "", statement)
        if not statement or statement.startswith(("using ", "typedef ", "friend ", "enum ", "struct ", "class ")):
            continue
        if re.match(rf"~?{name}\s*\(", statement) and re.search(r"=\s*(delete|default)", statement):
            continue
        if not statement.startswith("static "):
            return False
        if "(" in statement:
            functions += 1
    return functions > 0


def headers(folder, recursive, extensions=(".h",)):
    for root, dirs, files in os.walk(folder):
        dirs[:] = sorted(d for d in dirs if not (root == folder and d in SKIPPED))
        for name in sorted(files):
            if name.endswith(extensions):
                yield os.path.join(root, name)
        if not recursive:
            break


def descendants(classes, roots):
    """Names deriving from any of `roots`, directly or not (roots included)."""
    result = set(roots)
    changed = True
    while changed:
        changed = False
        for cls in classes:
            if cls["name"] not in result and any(b in result for b in cls["bases"]):
                result.add(cls["name"])
                changed = True
    return result


FOUND = {}   # rule -> every key that breaks it, from the last check() (for --list)
RULES = ("views", "frame", "static", "model", "owned", "events", "lambdas", "deletes", "text")
SOURCE_RULES = ("owned", "lambdas", "deletes", "text")


def check(newui_classes, curvy_classes, allowed, files=(), sources_read=True):
    """`allowed`: rule -> the names still let through for it (RULES). `files`: (path, text, layer) of every curvy header and
    source to scan line by line. Without the sources, SOURCE_RULES are not judged complete, so their ALLOWED entries are not
    reported as stale."""
    everything = newui_classes + curvy_classes
    views = descendants(everything, {"View"})
    controllers = descendants(everything, {"Controller"})
    frames = descendants(everything, {"Frame"})
    models = descendants(everything, {"Model"})
    components = descendants(everything, {"Component"})
    problems = []
    breaking = {rule: set() for rule in RULES}

    def report(rule, cls, text):
        breaking[rule].add(cls["name"])
        if cls["name"] not in allowed.get(rule, set()):
            problems.append(f"{cls['file']}:{cls['line']}: {cls['name']} {text}")

    def reportKey(rule, key, where, text):
        breaking[rule].add(key)
        if key not in allowed.get(rule, set()):
            problems.append(f"{where}: {text}")

    aliases = {m.group(1) for _, text, _ in files for m in FUNCTION_ALIAS.finditer(stripCode(text))}
    for cls in everything:
        cls["events"] = cls["events"] + [(name, line) for full, name, line in cls.get("values", [])
                                         if full.split("::")[-1] in aliases and (name, line) not in cls["events"]]
    callbacks = {name for cls in everything if cls["name"] in components for name, _ in cls["events"]}
    for path, text, layer in files:
        for rule, key, line, message in scan(path, text, layer, callbacks):
            if rule == "owned?":
                if key in components:
                    reportKey("owned", key, f"{path}:{line}", f"{key} is a newui::Component in std::{message}: give it an owner "
                                                               f"(addChild, createOwned) and keep a plain pointer")
                continue
            reportKey(rule, key, f"{path}:{line}", message)
    for cls in curvy_classes:
        if cls["name"] in components:
            for name, line in cls["events"]:
                reportKey("events", f"{cls['name']}::{name}", f"{cls['file']}:{line}",
                          f"{cls['name']}::{name} is a std::function event: make it a newui::Delegate (a query Delegate, the "
                          f"result a reference last parameter, when it returns a value) so listeners subscribe with connect")
    newui_components = descendants(newui_classes, {"Component"})
    reachable = descendants(curvy_classes, newui_components)
    curvy_components = {c["name"] for c in curvy_classes if any(b in reachable for b in c["bases"])}
    curvy_by_name = {}
    for c in curvy_classes:
        curvy_by_name.setdefault(c["name"], []).append(c)
    for cls in curvy_classes:
        for full, name, line in cls["values"]:
            if componentType(full, cls["file"], newui_components, curvy_components, curvy_by_name):
                reportKey("owned", f"{cls['name']}::{name}", f"{cls['file']}:{line}",
                          f"{cls['name']}::{name} holds the newui::Component {full} by value: give it an owner (addChild, createOwned) "
                          f"and keep a plain pointer, or use a plain class if it only needs the arithmetic")

    for cls in curvy_classes:
        isView = cls["name"] in views or cls["name"] in controllers
        held = sorted({f"{member} ({kind})" for kind, member in cls["members"] if kind in views})
        if held and not isView:
            if cls["role"] is not None:
                if cls["role"] not in ROLES:
                    problems.append(f"{cls['file']}:{cls['line']}: {cls['name']}: unknown @ui role '{cls['role']}' (one of {sorted(ROLES)})")
                elif len(cls["reason"].split()) < 3:
                    problems.append(f"{cls['file']}:{cls['line']}: {cls['name']}: the @ui role={cls['role']} marker needs a reason after a "
                                    f"colon, at least a few words: // @ui role={cls['role']}: <why this class may hold views>")
            else:
                report("views", cls, f"keeps views ({', '.join(held)}) but is not a view: derive it from newui::SubView (or Panel) and load "
                                     f"its content as its own child (CLAUDE.md, 'UI classes are views')")
        kept = sorted({f"{member} ({kind})" for kind, member in cls["members"] if kind in frames})
        kept += [f"{name} (Connections)" for name in cls["connections"]]
        if kept and not isView:
            report("frame", cls, f"keeps {', '.join(kept)} but is not a view or a controller: subscribe with Component::connect from "
                                 f"the view or controller the work belongs to")
        if cls["staticOnly"]:
            report("static", cls, "has only static members: make them free functions, or members of the class that uses them")
        if cls["name"].endswith("Model") and cls["name"] not in models:
            report("model", cls, "is named a model but does not derive from newui::Model: derive it and fire onChanged, or rename it")
    for rule in RULES:
        if rule in SOURCE_RULES and not sources_read:
            continue
        for name in sorted(allowed.get(rule, set()) - breaking[rule]):
            problems.append(f"{name} is in ALLOWED['{rule}'] in tools/checkViewOwnership.py but no longer breaks that rule: take it out")
    FOUND.clear()
    FOUND.update(breaking)
    return problems


def selfTest():
    newui = parse("newui.h", "class View : public Component {};\nclass SubView : public View {};\nclass Label : public SubView {};\nclass Controller {};\n"
                             "class Component {};\nclass Frame : public Component {};\nclass Model : public Component {};\n"
                             "class Binding : public Component {};\nclass Image : public Component {};\n")
    cases = {
        "views in a nested struct": ("class Docks {\n  struct Part {\n    newui::Label* label = nullptr;\n  };\n  Part parts_[4];\n};\n",
                                     ["Docks"]),
        "views in a container": ("class Chips {\n  std::vector<newui::SubView*> chips_;\n};\n", ["Chips"]),
        "owned views in a container": ("class Rows {\n  std::map<std::string, std::unique_ptr<Label>> rows_;\n};\n", ["Rows"]),
        "a container of plain values": ("class Plain {\n  std::vector<int> values_;\n  std::map<std::string, double> named_;\n};\n", []),
        "a frame kept by a plain class": ("class Wrap {\n  newui::Frame& frame_;\n};\n", ["Wrap"]),
        "a Connections member": ("class Hooks {\n  newui::Connections connections_;\n};\n", ["Hooks"]),
        "a controller keeping its frame": ("class C2 : public newui::Controller {\n  newui::Frame& frame_;\n};\n", []),
        "static functions only": ("class Menus {\npublic:\n  static int a();\n  static void b(int x) { (void)x; }\n"
                                  "  static constexpr int kMax = 3;\n  Menus() = delete;\n};\n", ["Menus"]),
        "a static and a member function": ("class Mixed {\npublic:\n  static int a();\n  void b();\n};\n", []),
        "static constants only": ("class Limits {\npublic:\n  static constexpr int kMax = 3;\n};\n", []),
        "a member template is not static": ("class T1 {\n  static int a();\n  template <typename T>\n  T* find() const { return nullptr; }\n};\n",
                                            []),
        "a model that is not a newui::Model": ("class ThingModel {\n  int x_ = 0;\n};\n", ["ThingModel"]),
        "a newui::Model": ("class GoodModel : public newui::Model {\n  int x_ = 0;\n};\n", []),
        "a wrapper holding a loaded view": ("class Card {\n  newui::SubView* card_ = nullptr;\n};\n", ["Card"]),
        "a reference to its parent": ("class Strip {\n  newui::SubView& parent_;\n};\n", ["Strip"]),
        "owning a view in a unique_ptr": ("class Owner {\n  std::unique_ptr<newui::Label> label_;\n};\n", ["Owner"]),
        "a view": ("class Panel : public newui::SubView {\n  newui::Label* title_ = nullptr;\n};\n", []),
        "a view through a curvy base": ("class P : public newui::SubView {};\nclass Q : public P {\n  Label* l_;\n};\n", []),
        "a controller": ("class Ctl : public newui::Controller {\n  newui::SubView* v_;\n};\n", []),
        "a marked dialog": ("// @ui role=dialog: runs the dialog on the stack and keeps its controls while open\nclass Dlg {\n"
                            "  newui::Label* l_;\n};\n", []),
        "a marker without a reason": ("// @ui role=session\nclass S {\n  newui::Label* l_;\n};\n", ["needs a reason"]),
        "a marker with too short a reason": ("// @ui role=builder: ok\nclass B {\n  newui::Label* l_;\n};\n", ["needs a reason"]),
        "a tool marker": ("// @ui role=tool: the trace tool's figure labels and their field\nclass T {\n  newui::Label* l_;\n};\n", []),
        "a model held by value": ("class M : public newui::Model {\n};\nclass Owner {\n  M model_;\n  M* other_ = nullptr;\n"
                                  "  M make() const;\n  void f() { M local; }\n};\n", ["Owner::model_"]),
        "a newui Component held by value": ("class Q {\n  newui::Binding binding_;\n};\n", ["Q::binding_"]),
        "a plain struct named like a newui Component, in the same header": (
            "class Keys {\n  struct Binding {\n    int key;\n  };\n  struct Conflict {\n    Binding first;\n  };\n};\n", []),
        "a plain type qualified by a curvy class": ("class P {\n  Extract::Image image_;\n};\n", []),
        "an unknown role": ("// @ui role=helper\nclass H {\n  newui::Label* l_;\n};\n", ["unknown"]),
        "locals and parameters": ("class Free {\n  void f(newui::SubView& parent) { newui::View* found = nullptr; }\n};\n", []),
        "a nested struct's members are its own": ("class Outer {\n  struct In {\n    int x;\n  };\n  int y_;\n};\n", []),
        "a comment is not a member": ("class C {\n  // newui::SubView* old_;\n};\n", []),
    }
    failed = 0
    for title, (source, expected) in cases.items():
        problems = check(newui, parse("t.h", source), {})
        if len(problems) != len(expected) or any(e not in p for e, p in zip(expected, problems)):
            print(f"self-test FAILED: {title}: {problems}")
            failed += 1
    stale = check(newui, parse("t.h", "class Fine {};\n"), {"views": {"Fine"}})
    if len(stale) != 1 or "no longer breaks" not in stale[0]:
        print(f"self-test FAILED: a stale ALLOWED entry: {stale}")
        failed += 1
    other = check(newui, parse("t.h", "class Both {\n  static int a();\n};\n"), {"views": {"Both"}})
    if not any("only static" in p for p in other):
        print(f"self-test FAILED: an entry for one rule must not let a class through another: {other}")
        failed += 1
    # The rules that read every file: (title, path, source, layer, the texts expected in the problems).
    files = [
        ("an event on a view", "t.h", "class V : public newui::SubView {\npublic:\n  std::function<void(int)> onDone;\n"
                                      "  std::function<bool()> filter_ = nullptr;\n};\n", None, ["V::onDone", "V::filter_"]),
        ("a std::function in a plain struct", "t.h", "struct Row {\n  std::function<void()> run;\n};\n", None, []),
        ("a std::function parameter or result", "t.h", "class W : public newui::SubView {\npublic:\n  void set(std::function<void()> f = {});\n"
                                                        "  std::function<void()> make() const;\n};\n", None, []),
        ("a model in a shared_ptr", "t.cpp", "void f() {\n  auto m = std::make_shared<GoodModel>();\n  std::unique_ptr<int> n;\n}\n",
         None, ["GoodModel"]),
        ("a lambda stored in another object's event", "t.cpp",
         "void A::f() {\n  strip_->onUse = [this](int i) { use(i); };\n  option.get = [this]() { return 1; };\n"
         "  onLocal = [this]() {};\n  other.onDone = [](int) {};\n}\n", None, ["strip_->onUse"]),
        ("a byte-wise conversion", "t.cpp", "std::wstring w(const std::string& name) {\n  return std::wstring(name.begin(), name.end());\n}\n",
         None, ["`name`"]),
        ("a local widen helper", "t.cpp", "static std::wstring widen(const std::string& s) {\n  std::wstring out;\n  return out;\n}\n",
         None, ["local `widen`"]),
        ("a widen that forwards to utf8", "t.cpp", "static std::wstring widen(const std::string& s) {\n  return utf8ToWide(s);\n}\n",
         None, []),
        ("an event on a Component defined in a .cpp", "t.cpp",
         "namespace {\n  class Keys : public newui::SubView {\n  public:\n    std::function<void(bool)> step_;\n  };\n}\n", None, ["Keys::step_"]),
        ("a .cpp class of only static members", "t.cpp", "namespace {\n  struct Maths {\n    static double grayOf(double r);\n  };\n}\n",
         None, ["Maths"]),
        ("a lambda stored in a Component's std::function member", "t.cpp",
         "class Ed : public newui::SubView {\npublic:\n  std::function<void()> doThing;\n};\n"
         "void f() {\n  obj->doThing = [this]() {};\n}\n", None, ["obj->doThing", "Ed::doThing"]),
        ("an event through a std::function alias", "t.h",
         "class G : public newui::SubView {\npublic:\n  using Done = std::function<void(int)>;\n  void setDone(Done d);\nprivate:\n"
         "  Done done_;\n  int count_ = 0;\n};\n", None, ["G::done_"]),
        ("a hand delete", "t.cpp", "void f() {\n  view->destroy();\n  delete view;\n  delete[] buffer;\n  // delete old;\n}\n", None,
         ["delete view"]),
        ("a lambda stored in a plain struct's std::function field", "t.cpp",
         "struct Entry {\n  std::function<void()> doThing;\n};\nvoid f() {\n  entry.doThing = [this]() {};\n}\n", None, []),
    ]
    model = parse("m.h", "class GoodModel : public newui::Model {};\n")
    for title, path, source, layer, expected in files:
        classes = parse(path, source) + model
        problems = check(newui, classes, {}, [(path, source, layer)])
        if len(problems) != len(expected) or any(e not in p for e, p in zip(expected, problems)):
            print(f"self-test FAILED: {title}: {problems}")
            failed += 1
    unread = check(newui, [], {"lambdas": {"x: y->onZ"}}, [], sources_read=False)
    if unread:
        print(f"self-test FAILED: without the sources a source rule's entries are not stale: {unread}")
        failed += 1
    return failed == 0


def sourceFiles(folder):
    for root, dirs, files in os.walk(folder):
        dirs[:] = sorted(d for d in dirs if d not in SKIPPED)
        for name in sorted(files):
            if name.endswith((".h", ".cpp")):
                yield os.path.join(root, name)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    parser.add_argument("--stamp")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--hook", action="store_true")
    args = parser.parse_args()
    if args.hook:
        import json
        try:
            edited = json.load(sys.stdin).get("tool_input", {}).get("file_path", "")
        except ValueError:
            return 0
        if not edited.endswith((".h", ".cpp")):
            return 0
    newui = os.path.join(args.root, "3rdparty", "newui", "include", "newui")
    if not os.path.isdir(newui):
        return 0 if args.hook else 1
    if not selfTest():
        return 2
    if args.self_test:
        print("checkViewOwnership: self-test passed")
        return 0
    newui_classes = []
    for path in headers(newui, True):
        with open(path, encoding="utf-8", errors="replace") as f:
            newui_classes += parse(path, f.read())
    our_classes = []
    files = []
    for folder in CHECKED:
        for path in sourceFiles(os.path.join(args.root, folder)):
            with open(path, encoding="utf-8", errors="replace") as f:
                text = f.read()
            shown = os.path.relpath(path, args.root).replace(os.sep, "/")
            our_classes += parse(shown, text)
            files.append((shown, text, None))
    problems = check(newui_classes, our_classes, {} if args.list else ALLOWED, files, True)
    if args.list:
        print("ALLOWED = {")
        for rule in RULES:
            names = sorted(FOUND.get(rule, ()))
            if not names:
                print(f'    "{rule}": set(),')
                continue
            print(f'    "{rule}": {{')
            for name in names:
                print(f"        {name!r},")
            print("    },")
        print("}")
        return 0
    out = sys.stderr if args.hook else sys.stdout
    for problem in problems:
        print(f"error: {problem}", file=out)
    if problems:
        if args.hook:
            print("Fix the design rather than adding to ALLOWED (CLAUDE.md, 'UI classes are views').", file=sys.stderr)
            return 2
        return 1
    if args.stamp:
        with open(args.stamp, "w") as f:
            f.write("ok\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
