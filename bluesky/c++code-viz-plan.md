markdown
# Implementation Plan: High-Performance C++ Code Visualization Pipeline

This plan outlines the architecture and tasks required to build an asynchronous data-extraction pipeline 
using **Clang LibTooling** to feed structural metadata (Memory Layouts and Control Flow Graphs) directly 
into a native desktop editor canvas rendered with **Blend2D**.

---

## 1. Architecture Overview

To achieve 120+ FPS editor rendering during active typing, data extraction is decoupled from the UI thread 
via an asynchronous worker pattern. 
Use code with caution.

[ Code Modifications ] ──> [ Debounce Timer (300ms) ]
│
▼
[ Background Worker Thread ]
├── Parses AST & Clang CFG
└── Packs plain-old-data (POD) types
│
▼
[ Lock-Free SPSC Queue ]
│
▼
[ UI Thread (Blend2D Loop) ]
├── Pops payload from queue
├── Generates geometry & paths
└── Rasterizes/Blits to Screen

---

## 2. Component Layout & Directory Structure

Ensure the project codebase matches or implements the following layout:

```text
src/
├── visualization/
│   ├── include/
│   │   ├── visual_data_types.h        # POD types passed between threads
│   │   ├── ast_layout_extractor.h     # Clang AST RecursiveASTVisitor for types
│   │   ├── cfg_extractor.h            # Clang CFG extractor for loops/branches
│   │   └── visual_pipeline_manager.h  # Managing thread pools, queues, debouncers
│   └── src/
│       ├── ast_layout_extractor.cpp
│       ├── cfg_extractor.cpp
│       └── visual_pipeline_manager.cpp
└── ui/
    └── renderer/
        └── blend2d_overlay_painter.cpp # Maps extracted data to Blend2D primitives
```

---

## 3. Implementation Phases

### Phase 1: Shared Visual Data Primitives (`visual_data_types.h`)
Define lean structures devoid of pointer-heavy Clang objects so they can safely pass across thread boundaries without lifetime crashes.

* [ ] Implement `FieldVisualData` containing `name`, `typeName`, `offsetBits`, `sizeBits`, and an `isPadding` flag.
* [ ] Implement `StructVisualLayout` containing the collection of fields, total size, and alignment parameters.
* [ ] Implement `CFGBlockVisualData` tracking `blockId`, `startLine`, `endLine`, `isLoopHeader`, and a vector of `successorBlockIds`.
* [ ] Implement `FunctionCFGVisualData` collecting block metrics per function entity.

### Phase 2: Memory Layout Extraction (`ast_layout_extractor.cpp`)
Hook into Clang’s translation unit analysis to resolve byte offsets.

* [ ] Subclass `clang::RecursiveASTVisitor` targeting `VisitCXXRecordDecl`.
* [ ] Skip forward declarations using `.isThisDeclarationADefinition()`.
* [ ] Query `context.getASTRecordLayout(declaration)` to pull low-level offsets.
* [ ] Implement inline padding detection: Compare consecutive field bit-offsets. If a gap exists, generate a dummy `[padding]` record.
* [ ] Calculate tail padding by comparing the total tracked payload size against `layout.getSize()`.

### Phase 3: Control Flow Graph Resolution (`cfg_extractor.cpp`)
Turn structural syntax blocks into directed graph flows using Clang's static analysis engine.

* [ ] Implement a visitor targeting `VisitFunctionDecl` containing execution bodies.
* [ ] Configure `clang::CFG::BuildOptions`, setting `AddImplicitDtors = true` to accurately track modern RAII scopes and stack teardowns.
* [ ] Invoke `clang::CFG::buildCFG()` to calculate block relations.
* [ ] Traverse the generated block array. Use `clang::SourceManager` to convert entry/exit statement coordinates into discrete line number arrays (`startLine`, `endLine`).
* [ ] Evaluate `.getLoopTarget()` to flag cyclic paths for specific formatting treatments.

### Phase 4: Thread Orchestration & Pipeline Management (`visual_pipeline_manager.cpp`)
Protect the UI main thread from blocking delays over multi-million line codebases.

* [ ] Establish an asynchronous worker lane leveraging a single-producer single-consumer (`SPSC`) lock-free queue.
* [ ] Implement a debounce mechanism (300ms window): Reset the timer on incoming keystrokes so parsing triggers only when typing pauses.
* [ ] Initialize `clang::tooling::runToolOnCodeWithArgs` using file mapping arguments pulled dynamically from `compile_commands.json`.
* [ ] Enqueue computed payloads to the UI thread and signal an OS window invalidate/dirty region event.

### Phase 5: Blend2D Composition Engine (`blend2d_overlay_painter.cpp`)
Transform extracted models into hardware-accelerated vectors.

* [ ] Map struct layouts to horizontal byte-packing visualizations:
  * Draw fields using crisp fill styles: `BLRgba32(0x10, 0xB9, 0x81, 0x44)` for valid data.
  * Draw padding spaces using distinctive hatched patterns or contrasting caution strokes: `BLRgba32(0xEF, 0x44, 0x44, 0x33)`.
* [ ] Translate the control flow paths into smooth ribbon networks:
  * For forward branches: Generate flowing S-curves utilizing `BLPath::cubicTo`.
  * For backward loop jumps: Route sweeping, expansive curves along the outer text margins using `BLRgba32(0xEF, 0x44, 0x44, 0xAA)`.
* [ ] Optimize rendering cycles: Reuse single allocation path instances (`BLPath::clear()`) instead of recreating buffers inside loop frames.

---

## 4. Edge Cases & Structural Guardrails

* **Handling Fragmented / Broken AST States:** Users spend most of their editing time in a state of broken syntax (missing semicolons, 
unmatched brackets). When `buildCFG()` fails to evaluate, **do not purge the visualization**. Implement a fallback engine that retains 
the last known structurally sound data frame, mapping it spatially using line offsets until a successful compile cycle occurs.
* **Macro Expansion Visuals:** If structural lines contain nested code macros, `SourceManager::getSpellingLineNumber` might output 
unexpected lines. Ensure the pipeline filters out `.isMacroID()` tokens gracefully or flags them explicitly so the layout doesn't 
warp or glitch.
* **Dynamic Node Culling:** For massively complex routines, hundreds of branch paths might exist simultaneously. Apply viewport culling 
checks (`BLRect::contains`) against active scrolling zones. Skip drawing lines outside the view to prevent wasting CPU rasterization cycles.
