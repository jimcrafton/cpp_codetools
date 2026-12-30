# Documentation

| Start here | For |
|---|---|
| [User guide](guide/README.md) | Using the IDE |
| [Design docs](design/README.md) | Understanding and changing the code |
| [Building and testing](design/developing.md) | Setting up a development machine |
| [Feature roadmap](feature-roadmap.md) | What is built, what is next |

The rest of this folder is reference pages and plans. A plan records what was decided and why, often with an "as built" section. When a plan and the
design docs disagree about today's code, trust the design docs, and the code over both.

## Reference

| Page | About |
|---|---|
| [py-codetools-module.md](py-codetools-module.md) | The `codetools` Python module |
| [fonts-and-colors.md](fonts-and-colors.md) | Editor fonts and colors, and the settings behind them |
| [ide-mcp-security.md](ide-mcp-security.md) | What MCP clients may do, and how that is enforced |
| [component-ownership-audit.md](component-ownership-audit.md) | Code that still breaks the ownership rules |
| [benchmarks.md](benchmarks.md), [performance baseline](<cpp_codetools performance baseline summary.md>) | How speed is measured; results of December 2026 |
| [large-files.md](large-files.md) | Large files: limits, measurements, techniques |
| [storage-and-caching.md](storage-and-caching.md) | Why source stays text, and what is cached |

## Plans that are built, wholly or mostly

| Plan | Still open |
|---|---|
| [ide-plan.md](ide-plan.md): the IDE | See the roadmap |
| [solution-explorer-plan.md](solution-explorer-plan.md): the explorer | |
| [class-view-plan.md](class-view-plan.md): class browser and diagrams | |
| [debugger-plan.md](debugger-plan.md) | Panels for memory, threads and more; data tips |
| [ide-claude-panel-plan.md](ide-claude-panel-plan.md) | C-7 slash commands, and the later proposals |
| [ide-bob-plan.md](ide-bob-plan.md) | B-5, views specific to bob |
| [bob-proposal-debugging.md](bob-proposal-debugging.md), [bob-bobc-changes-for-ide.md](bob-bobc-changes-for-ide.md) | Partly built, in the bob repository |
| [gui-test-harness-plan.md](gui-test-harness-plan.md) | |
| [msi-tool-plan.md](msi-tool-plan.md): `winstaller`, in its own repository | |

## Plans not built, or not checked lately

- [remote-host-plan.md](remote-host-plan.md): working on another computer or in WSL
- [nextgen-editor-plan.md](nextgen-editor-plan.md), [c++code-viz-plan.md](c++code-viz-plan.md),
  [Next-Generation C++ Code Visualization Editor](<Next-Generation C++ Code Visualization Editor-plan.md>): struct layout, control flow, ownership views
- [figma-support-plan.md](figma-support-plan.md), [figma-layout-plan.md](figma-layout-plan.md), [figma-layout-plan-v1.md](figma-layout-plan-v1.md): Figma to newui
- [ui-json5-diff-visualizer-plan.md](ui-json5-diff-visualizer-plan.md): a visual diff for `.newui` files
- [version-rc-plan.md](version-rc-plan.md): version resources

## Superseded

- [vsix-plan.md](vsix-plan.md): the Visual Studio extension, now frozen
- [integrate-claude-plan.md](integrate-claude-plan.md): Claude in Visual Studio
- [agent-sdk-optimization.md](agent-sdk-optimization.md): notes from the same time on using fewer tokens
- [screenshots.md](screenshots.md): pictures of the extension

The `.docx` files are saved research chats: sources for ideas, not descriptions of this code.

## Fonts

The IDE ships with these fonts:

- https://github.com/githubnext/monaspace
- https://github.com/be5invis/Iosevka/releases/tag/v34.9.0
- https://github.com/tonsky/FiraCode
- https://github.com/microsoft/cascadia-code/releases/tag/v2407.24
