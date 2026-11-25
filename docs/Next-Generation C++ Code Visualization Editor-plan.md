# Next-Generation C++ Code Visualization Editor — Plan

**Rendering engine:** Blend2D (JIT-compiled 2D vector pipeline)
**Semantic engine:** Clang / LibTooling / Clangd

## 1. Vision

Move beyond flat, static text files toward a spatial, semantically-aware editor that combines real-time Clang parsing, spatial interfaces, and live runtime data. The goal is to maximize developer velocity and minimize cognitive load on multi-million-line C++ codebases without lag.

```
+-------------------------------------------------------+
|  [Text Editor Pane]       |  [Live Architectural Map] |
|  template<typename T>     |  ClassA ---uses---> ClassB|
|  class Vector {           |    |                      |
|    T* data;               |    +---inherits---> Base  |
|  };                       |                           |
+---------------------------+---------------------------+
|  [Memory/Pointer HUD]     |  [Time-Travel Debugger]   |
|  Stack -> Heap [0x7FFF]   |  < 00:14:22 [===>] 00:18 >|
+-------------------------------------------------------+
```

## 2. Core Feature Areas

### 2.1 Real-Time Architectural & UML Mapping
- Instant diagram-as-code: auto-generate class/inheritance/collaboration diagrams from headers and source
- Namespace & include treemaps: zoomable heatmaps to spot bloated headers and circular dependencies
- Smart pointer & ownership graphs: directional arrows for `unique_ptr` / `shared_ptr` / `weak_ptr` relationships

### 2.2 Spatial, Infinitely Zoomable Canvases
- Code-bubbles style 2D plane: functions/structs as moveable, zoomable cards instead of flat file tabs
- Contextual "X-ray" lenses: hover over heavy template instantiations or `std::ranges` pipelines to see expanded types inline

### 2.3 Live Runtime & Memory HUDs
- In-editor memory layout visualizer: stack/heap blocks colored by lifetime, alignment padding, cache-miss frequency
- Inline execution timelines: time-travel debugging in the gutter, scrubbing through loop iterations and mutations

### 2.4 Zero-Cost Abstraction & Template Inspection
- "Unrolled ghost layer": toggle to expand templates, macros, and `if constexpr` branches as semi-transparent inline code
- Concepts & constraints matrix: visual grid showing which constraint clause failed (red/green) next to compiler errors

### 2.5 Native Memory Layout & Alignment HUD
- Interactive struct padding maps: 2D byte-grid diagram showing wasted alignment padding, with a "reorder for efficiency" action
- VTable and memory layout tree: panel mapping virtual method table layout and pointer offsets for polymorphic classes

### 2.6 Dependency & Include Heatmaps
- "Blast radius" explorer: highlight all files depending on a header; nodes glow brighter for higher recompilation cost
- Include minimizer HUD: fade out unused `#include`s, suggest forward declarations

### 2.7 Hardware-Aware Profiling Visualizers
- Flame graph gutters: background heatmap per line from Perf/VTune/Tracy data (hot paths in amber/crimson)
- Thread contention ribbons: visualize blocking on `std::mutex` or `std::async` contention alongside parallel code

## 3. Architectural Trade-Offs

| Capability | Best Native Tech Stack | Technical Bottleneck | Mitigation Strategy |
|---|---|---|---|
| Ultra-fast UI rendering | Dear ImGui or Qt Quick (RHI) | CPU–GPU serialization lag on 100k+ nodes | Compute shaders for graph layouts; spatial hashing to cull off-screen graphics |
| Deep code semantics | libclang / Clangd LSP extensions | Memory-heavy indexing structures | Incremental parsing; background compilation databases (`compile_commands.json`) |
| Real-time profiling overlay | Sampling API hooks + hardware counters | UI thread stutter during heavy data ingestion | Decouple data collection into a lock-free ring buffer on a worker thread |

**Open design question:** target a plugin/extension for an existing IDE (VS Code, CLion, Visual Studio) vs. a standalone IDE built for graphics/game/systems programming.

## 4. Rendering Engine: Blend2D

Chosen for its JIT-compiled 2D vector pipeline — near-instant rendering of primitives, sub-pixel text, and smooth antialiased paths without GPU-CPU sync bottlenecks.

### 4.1 In-Gutter Memory & Struct Padding Strip
- Query `ASTContext::getASTRecordLayout` asynchronously
- Render a horizontal segmented bar for struct size in bytes:
  - Payload fields: solid fill `BLRgba32(0x3B, 0x82, 0xF6, 0xFF)`
  - Alignment padding: hatch pattern / amber `BLRgba32(0xF5, 0x9E, 0x0B, 0xFF)`
- Hover shows offset/size tooltip and highlights the corresponding source line

### 4.2 High-Density AST & Control Flow Overlays
- Curved control-flow ribbons (`BLPath::cubicTo`) in a margin track between line numbers and code
  - Green: branch prediction hits / hot paths (PGO-fed)
  - Dashed: `try`/`catch` linkage across large functions
- Scope nesting brackets replacing vertical indent lines, colored by cyclomatic complexity

### 4.3 Asynchronous Dependency / "Blast Radius" Mini-Radar
- Dependency graph solved on a background worker thread
- Force-directed layout rendered into an off-screen `BLImage`, then blitted to screen
- Spatial bounding-box (`BLRect`) culling of off-screen nodes/paths to sustain 120+ FPS at scale

### 4.4 Pipeline Architecture

```
[Clang Tooling / LSP Worker Thread]
               ?
               ?  (AST Record Layout / CFG / Include Graph)
   [Lock-free Circular Buffer]
               ?
               ?  (Visual Layout Coordinates)
[Blend2D Rasterization Thread]
    ??? BLContext::begin(blImage)
    ??? BLPath (Bezier curves, padding rectangles, heat strips)
    ??? BLContext::fillPath() / strokePath()
    ??? BLContext::end()
               ?
               ?
[Native OS Window Framebuffer (DirectX / Metal / Wayland)]
```

### 4.5 Performance Best Practices
- Persist `BLPath` allocations; use `BLPath::clear()` and reuse buffers across scroll/zoom events
- Layer-cache static visuals (inactive dependency graph, memory layout) into a `BLImage`; re-rasterize only on AST change
- Use hinted `BLFont` glyph runs for crisp sub-pixel micro-labels (e.g., byte offsets)

## 5. Clang LibTooling Data-Extraction Pipeline

Runs asynchronously; streams lightweight, layout-ready structures to the UI thread via lock-free primitives. Never passes raw `clang::Decl*`/`clang::Stmt*` to the UI thread.

### 5.1 Struct/Class Memory Layout Data Structures

```cpp
struct FieldVisualData {
    std::string name;
    std::string typeName;
    uint64_t offsetBits;
    uint64_t sizeBits;
    bool isPadding = false;
};

struct StructVisualLayout {
    std::string structName;
    uint64_t totalSizeBits;
    uint64_t alignmentBits;
    std::vector<FieldVisualData> fields;
};

struct ControlFlowEdge {
    uint32_t startLine;
    uint32_t endLine;
    enum class Type { Loop, BranchTrue, BranchFalse, Exception } type;
};
```

### 5.2 Struct Layout Extraction — `VisualDataExtractor`

- `RecursiveASTVisitor<VisualDataExtractor>` visiting `CXXRecordDecl`
- Skips forward declarations / invalid decls
- Uses `ASTContext::getASTRecordLayout` for size/alignment
- Walks `declaration->fields()`, detects inter-field padding by comparing running offset to `layout.getFieldOffset(...)`
- Detects tail padding by comparing final offset to total struct size
- Emits `StructVisualLayout` with ordered `FieldVisualData` (including synthetic `[padding]` / `[tail padding]` entries)

### 5.3 Asynchronous Integration

```
[ Code Modifications / Keypresses ]
               ?
               ?
    [ Debounce Timer (e.g., 300ms) ]
               ?
               ?
[ Spawn Clang LibTooling Task on Background Worker ]
??? Parses Clang AST via ASTConsumer / Visitor
??? Generates 'StructVisualLayout' payload
               ?
               ?
[ Thread-Safe SPSC Circular Buffer / Queue ]
               ?
               ?
[ UI Thread / Blend2D Composition Loop ]
??? Pops payload from queue
??? Converts data into BLPath / BLRect boundaries
??? Triggers UI invalidation / Redraw
```

Key points:
- Debounce (~300ms) to avoid parsing on every keystroke
- Dispatch to a worker pool; build `compile_commands.json`-derived arguments per file
- Run LibTooling in-memory over the dirty buffer (`clang::tooling::runToolOnCodeWithArgs`)
- Push results through a thread-safe queue; trigger a window redraw

### 5.4 UI-Thread Rendering of Struct Overlay

- Compute `width = (field.sizeBits / 8.0) * pixelsPerByte` per field
- Padding fields: red-tinted fill/stroke (`0xEF4444`)
- Payload fields: green-tinted fill/stroke (`0x10B981`)
- Advance `currentX` per field to lay out the segmented bar left-to-right

## 6. Control Flow Graph (CFG) Generation

Uses Clang's built-in `clang::CFG` class to transform a function body into a directed graph of basic blocks.

### 6.1 CFG Visual Data Structures

```cpp
struct CFGBlockVisualData {
    uint32_t blockId;
    uint32_t startLine;
    uint32_t endLine;
    bool isLoopHeader = false;
    bool isExceptionHeader = false;
    std::vector<uint32_t> successorBlockIds;
};

struct FunctionCFGVisualData {
    std::string functionName;
    uint32_t entryBlockId;
    uint32_t exitBlockId;
    std::vector<CFGBlockVisualData> blocks;
};
```

### 6.2 CFG Extraction — `CFGVisualExtractor`

- `RecursiveASTVisitor` targeting `VisitFunctionDecl`
- Skips functions without a body or with invalid decls
- Builds CFG via `clang::CFG::buildCFG` with `AddImplicitDtors = true` (RAII-aware) and `AddInitializers = true`
- Records entry/exit block IDs
- Per basic block:
  - Maps statements to source line ranges via `SourceManager::getSpellingLineNumber`
  - Flags loop headers via `block->getLoopTarget()`
  - Records successor block IDs via `block->succs()`

### 6.3 Rendering CFG Ribbons in Blend2D

- For each block, compute Y positions from `startLine`/`endLine` and `lineHeight`
- For each successor edge, draw a `BLPath` cubic Bézier from source block to target block in a left-margin gutter (baseline x ? 40px)
  - Forward branches: smooth forward-sweeping S-curve, soft blue (`0x3B82F6`)
  - Backward/loop jumps: wider outward-sweeping curve, warning crimson (`0xEF4444`)
- Skip blocks with unresolved (`0`) start/end lines (compiler-internal blocks)

### 6.4 Handling Broken AST During Active Typing

- `buildCFG` frequently fails mid-edit (missing tokens, unclosed statements)
- Fallback: cache the last known-valid AST/CFG for a function and continue rendering "ghost" frames
- Maintain structural token bounds via lightweight spatial mapping (regex/token scan) so ghost graphs stay roughly aligned until the next successful parse

## 7. Open Decisions

1. **Extraction focus next steps:**
   - Extend CFG pipeline further, or
   - Handle broken/invalid AST states more robustly during active typing
2. **Deployment target:** plugin for an existing IDE vs. standalone IDE
3. **UX integration:** how user input and camera/zoom interact with Blend2D views (not yet detailed)
