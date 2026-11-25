# Plan: Figma-to-Framework (Win32/Blend2D) Layout Compiler

This plan outlines the implementation of a C++ translation/compiler pipeline that ingests Figma REST API JSON payloads and serializes them into a custom JSON5 schema. The framework uses a single root HWND, custom layout managers (Flex, Grid, Card), and renders everything via Blend2D.

## 1. System Architecture & Objectives
*   **Source Input:** Raw hierarchical JSON trees fetched via the Figma REST API (`/v1/files/`).
*   **Target Output:** A clean, human-readable JSON5 layout file that decouples visual layout updates from the C++ application binary.
*   **Transformation Philosophy:** Normalization. Collapse multi-layered design primitives (e.g., a Frame containing a Rectangle shape + a Text shape) into functional application views (e.g., `Button`, `TextField`, `CardLayoutView`).

## 2. Core Schema Definition (Target JSON5)
The target JSON5 configuration must map explicitly to the framework's internal layout capabilities.

```json5
{
  window: { title: "App Window", width: 1024, height: 768 },
  root: {
    type: "FlexLayoutView", // Maps to framework's flex layout manager
    id: "root_container",
    layout: { direction: "row", gap: 16, padding: 20 },
    children: [
      {
        type: "Button",
        id: "btn_action",
        width: 200,
        height: 48,
        text: "Submit",
        cornerRadius: 8.0,
        backgroundColor: "#2563EB",
        font: { family: "Inter", size: 14, weight: 600 }
      }
    ]
  }
}
```

## 3. Structural Normalization Rules
To map Figma shapes into functional layout blocks, implement a Compacting Reducer layer:

1.  **Layout Containers:**
    *   Figma `FRAME` with `layoutMode == "VERTICAL"` $\rightarrow$ `FlexLayoutView` with `direction: "column"`.
    *   Figma `FRAME` with `layoutMode == "HORIZONTAL"` $\rightarrow$ `FlexLayoutView` with `direction: "row"`.
    *   Extract Figma layout properties: `itemSpacing` $\rightarrow$ `gap`, `paddingTop/Bottom/Left/Right` $\rightarrow$ `padding`.
2.  **Interactive Elements (Compound Nodes):**
    *   Intercept frames prefixed with semantic names (e.g., `btn_*`, `input_*`, `txt_*`).
    *   Look ahead and scan children inside these semantic frames:
        *   If child `type == "TEXT"`, bubble its properties (`characters`, `fontSize`, `fontFamily`) up to the parent component properties.
        *   If child `type == "RECTANGLE"`, extract `fills` (convert RGBA array to Hex string) and `cornerRadius` to use as background styling properties.
3.  **Graphic Vector Elements:**
    *   If a node is a complex shape or operation (`VECTOR`, `BOOLEAN_OPERATION`, `ELLIPSE`), flag its unique Node ID so it can be programmatically exported via Figma's `/v1/images/` API as an SVG asset rather than parsed as primitives.

## 4. Phased Implementation Plan

### Phase 1: Pipeline Skeleton & Data Ingestion
- [ ] Create an ingestion module that handles HTTP requests to Figma's API (`/v1/files/{file_key}`).
- [ ] Set up JSON parsing using a modern library (`nlohmann/json`).
- [ ] Implement color space conversion utility (`ExtractHexColor`) that translates Figma's 0.0–1.0 RGBA floating-point object into a standard CSS/Blend2D compatible hex string `#RRGGBBAA`.

### Phase 2: Implement Tree Traversal & Normalization Engine
- [ ] Build a recursive node compiler function (`CompileFigmaNodeToFramework`).
- [ ] Implement lookahead matching for structural components:
    - [ ] Add support for collapsing `FRAME (btn_*)` + `RECTANGLE` + `TEXT` into a standalone `Button` node.
    - [ ] Add support for text boxes and labels from standalone `TEXT` nodes.
- [ ] Implement structure mappings for standard Layout Groups (`FlexLayoutView` and `GridLayoutView`) parsing `layoutMode`, sizing modes (`primaryAxisSizingMode`), and alignment vectors.

### Phase 3: Serialization (JSON5 Formatting)
- [ ] Write a serializer wrapper that formats output into standard-compliant JSON5 (allowing trailing commas and comments where appropriate for configuration maintenance).
- [ ] Map coordinate translations if children are locked to absolute boundaries (`absoluteBoundingBox` parsing relative to the parent bounding frame).

### Phase 4: Framework Verification & Validation
- [ ] Verify generated layout JSON5 outputs against the framework's existing manual initialization layouts.
- [ ] **Validation Test Case:** Compile a design variant with alternating hidden states, nested padding adjustments, and responsive parameters, and check if it parses flawlessly into the framework layout tree without compile errors.

## 5. Verification Checkpoints
*   **Constraint:** The compiler must *never* dump raw layout shapes (`RECTANGLE`, `VECTOR`) inside a Flex or Grid view without evaluating whether they form an interactive parent block or a graphical asset. Doing so breaks layout engine calculations.
*   **DPI/Scale Integrity:** Sizing dimensions extracted from Figma frames must accurately align with point units inside the system framework structure before being rendered by Blend2D.
