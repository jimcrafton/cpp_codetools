# Implementation Plan: Hierarchical JSON5 Diff Visualizer

This document details the architectural design and implementation strategy for building a high-performance, hierarchical JSON5 diff visualizer optimized for **UI View Hierarchies** using a custom **Win32 C++** frontend and **Blend2D** rendering canvas.

---

## 1. System Architecture & Pipeline

The system uses a strict decoupled three-stage pipeline to separate parsing, data comparison, and visual state rendering.

```
+------------------+     +------------------------+     +------------------------+
|   JSON5 Input    | --> |  Lossless AST Parser   | --> |  Semantic Tree Diff    |
| (Old & New Text) |     |  (Line / Token Track)  |     |  (LCS & Move Tracking) |
+------------------+     +------------------------+     +------------------------+
                                                                     |
                                                                     v
+------------------+     +------------------------+     +------------------------+
| GDI Window Paint | <-- | Blend2D Render Engine  | <-- | Flat Presentation List |
| (StretchDIBits)  |     |  (Gradient Clipping)   |     |  (Unified / Split Node)|
+------------------+     +------------------------+     +------------------------+
```

---

## 2. Lossless C++ JSON5 AST Parser

Standard DOM parsers sort keys and drop comments, which breaks text-continuity diffing. This architecture utilizes a hand-written **Recursive Descent Parser** that treats comments and unquoted keys as first-class structural nodes.

### Data Model Definitions
```cpp
enum class ASTNodeType { Object, Array, Property, Primitive, CommentLine };

struct ASTNode {
    ASTNodeType type;
    std::wstring key;          // Populated if an Object Property (handles unquoted JSON5 identifiers)
    std::variant<std::monostate, std::wstring, std::vector<std::shared_ptr<ASTNode>>> value;
    
    // Coordinates for matching text layers and interaction boundaries
    size_t startLine = 0;
    size_t endLine = 0;
    size_t startOffset = 0;
    size_t endOffset = 0;
    
    size_t structuralHash = 0; // Deterministic fingerprint excluding lines/comments
};
```

---

## 3. Structural UI Diffing & Move Tracking

Because the input represents a UI hierarchy, the diff algorithm treats objects as unordered property maps and arrays as highly ordered layout stacks (e.g., rendering layer order).

*   **Object Comparison:** Properties are paired directly by matching keys. Unmatched keys are flagged as `ADDED` or `REMOVED`.
*   **Array Comparison (LCS):** Uses a **Longest Common Subsequence (LCS)** algorithm to calculate the optimal sequential configuration, preventing index shifts from dirtying downstream subviews.
*   **Move Detection:** Elements skipped by the LCS matrix are verified against a global fingerprint hash pool. If an unmatched left node's hash exists anywhere in the right target array, it is classified as a `Moved` component rather than a generic deletion.

---

## 4. UI Layer & Blend2D Immediate-Mode Rendering

To handle deep view hierarchies seamlessly, the nested tree is converted into a **flat visual rendering list** matching the current active display configuration.

### View Layout Configurations
*   **Unified Mode:** Generates a single list. Updates display the `Removed` line block directly preceding the `Added` row wrapper.
*   **Split Mode (Side-by-Side):** Generates two parallel rendering streams. Insert empty dummy structural lines into the shorter stream to maintain perfect horizontal alignment across the dividing split.

### Blend2D High-Performance Render Loop
```cpp
struct VisualLine {
    int depth;
    std::wstring text;
    DiffStatus status;       // Unchanged, Added, Removed, Mutated, Moved
    bool isExpanded;
    bool isCollapsible;
    ASTNode* sourceNode;
};
```
Elements are drawn line-by-line using constant layout configurations (`LINE_HEIGHT = 24.0`, `INDENT_WIDTH = 20.0`). Only rows inside the active clipping window are rendered (Virtual Viewport).

---

## 5. Advanced UX & Long Text Handling

### A. Layout Component Clipping
To prevent deep nesting paths from spilling out of tree column bounds, a hard clip boundaries frame is calculated using Blend2D's alpha-gradients to transition overflow text smoothly to alpha-transparent near column boundaries.

### B. Interactive Win32 Native Tooltips
When a row is truncated, a standard native Win32 Tooltip control catches a callback notification (`TTN_GETDISPINFOW`) to stream out the complete view string on-demand, optimizing multimonitor desktop mapping and display space.

### C. Isolated Move Links (Anti-Spaghetti Rule)
*   **Passive State:** Moved elements display a crisp, stationary row badge highlighting their layer shift index (e.g., `[ 4 ➔ 1 ]`).
*   **Active State (Hover/Click):** Intercepting `WM_MOUSEMOVE` tracks user target interaction. Hovering over a shifted subview commands Blend2D to drop a smooth cubic bezier overlay path connecting the source and target columns dynamically.

---

## 6. Development Checklist

- [ ] **Phase 1: Lexer & Lossless Parser**
  - Implement line/column counting string scanners.
  - Implement a recursive descent builder emitting `ASTNode` structures.
  - Interleave single/multi-line comment streams into child arrays.
- [ ] **Phase 2: Diff Engine Core**
  - Build deterministic structural variant hashing.
  - Implement DP LCS matrix evaluation tracking algorithms.
  - Integrate parallel cross-move detection scans.
- [ ] **Phase 3: Presentation Flattening**
  - Construct expanding/collapsing node evaluation triggers.
  - Map dummy spacer element padding into side-by-side split arrays.
- [ ] **Phase 4: Blend2D & Win32 Presentation**
  - Configure double-buffered window loops mapped to GDI `StretchDIBits`.
  - Wire custom owner-draw pre-paint row clipping layers.
  - Hook `WM_MOUSEMOVE` coordinate checks for bezier overlay drawing tasks.
