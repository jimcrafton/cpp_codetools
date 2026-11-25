# Plan: Unified Figma-to-Win32/Blend2D Layout Framework Pipeline

This specification outlines the architecture, rules, schemas, and code implementations needed to build a complete design-to-code pipeline. The engine converts raw Figma REST API JSON payloads into a streamlined, decoupled runtime configuration, which is loaded and rendered by a single-root Win32 application utilizing Blend2D.

---

## 1. Architectural Architecture & Data Flow

The translation and execution ecosystem is split cleanly into two distinct phases: **The Compiler Pipeline (A)** and **The C++ Runtime Layout Engine (B)**.

```
PHASE A: THE COMPILER / TRANSLATION PIPELINE
[ Figma API JSON ] ──> [ Lookahead Compacting Reducer ] ──> [ Coordinate Space Normalizer ] ──> [ Output JSON5 ]

PHASE B: THE C++ RUNTIME FRAMEWORK PIPELINE
[ Read JSON5 ] ──> [ C++ In-Memory Node Tree ] ──> [ Layout Solver (Flex/Grid) ] ──> [ Blend2D Canvas Paint ]
```

### Core Architecture Principles:
1.  **Single Root HWND:** All rendering is driven through a single native window handling the `WM_PAINT` message. Legacy Win32 children (`WC_BUTTON`, etc.) are entirely bypassed.
2.  **Decoupled Layout State:** Layouts are represented by data objects. Visual modifications do not require binary recompilation.
3.  **Normalization Over Primitive Translation:** Raw vector graphics or shape components (e.g. `RECTANGLE` combined with `TEXT`) are synthesized into semantically typed UI components (e.g., `Button`).

---

## 2. Core Target Schema Definition

The intermediate translation output is stored as a structured design-token document matching the framework capabilities:

```json5
{
  window: { title: "Blend2D Runtime Application", width: 1024, height: 768 },
  root: {
    type: "FlexLayoutView",
    id: "main_layout",
    layout: { direction: "row", gap: 16, padding: 20 },
    children: [
      {
        type: "Button",
        id: "btn_submit",
        localX: 20.0,      // Calculated relative coordinate from compiler
        localY: 40.0,      // Calculated relative coordinate from compiler
        width: 200,
        height: 48,
        text: "Submit",
        cornerRadius: 8.0,
        backgroundColor: "#2563EBFF",
        font: { family: "Inter", size: 14, weight: 600 },
        flexGrow: 0
      }
    ]
  }
}
```

---

## 3. Structural Translation & Reduction Rules

### A. Coordinate Space Normalization Pass
Figma stores all layer layout boxes within global canvas space coordinates (`absoluteBoundingBox`). The compiler must recursively convert these properties down to local relative coordinates based on parent nodes.

*   **Local Metric Generation Formulas:**
    $$\text{localX}_{\text{child}} = \text{globalX}_{\text{child}} - \text{globalX}_{\text{parent}}$$
    $$\text{localY}_{\text{child}} = \text{globalY}_{\text{child}} - \text{globalY}_{\text{parent}}$$
*   **Context Passing:** The absolute coordinates of a newly parsed structural parent frame container overwrite the active `ParentContext` values passed downward into child nodes.

### B. Compound Shape Compacting
Figma designs build interactive components by nesting primitives. The compilation pass must catch specific structural naming scopes (e.g., layers prefixed with `btn_`, `input_`, or `card_`) and flatten them:

1.  If parent container name starts with `btn_`, set framework `type = "Button"`.
2.  Inspect immediate child layers:
    *   If child `type == "TEXT"`, extract internal characters and assign them to the parent control's `text` property. Bubble typographical style structures up.
    *   If child `type == "RECTANGLE"`, extract corner radii and background vector color maps to serve as layout decoration parameters. Remove the raw `RECTANGLE` child layer to prevent redundant engine loops.

### C. Layout Manager Directives Mapping
*   Figma `layoutMode == "VERTICAL"` $\rightarrow$ `FlexLayoutView` with `direction: "column"`.
*   Figma `layoutMode == "HORIZONTAL"` $\rightarrow$ `FlexLayoutView` with `direction: "row"`.
*   Figma `layoutGrow == 1.0` $\rightarrow$ `flexGrow: 1` layout directives tracking.

---

## 4. Source Implementation Stubs

The compiler modules utilize `nlohmann/json` to transform structural design entities cleanly:

### A. The Compiler Core Implementation (`figma_compiler.hpp`)
```cpp
#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include <vector>
#include <sstream>
#include <iomanip>
#include <algorithm>

using json = nlohmann::json;

struct ParentContext {
    double globalX = 0.0;
    double globalY = 0.0;
};

class FigmaLayoutCompiler {
public:
    FigmaLayoutCompiler() = default;

    json CompileFile(const json& figmaFileJson) {
        json frameworkOutput = json::object();
        frameworkOutput["window"] = { {"title", "Blend2D UI App"}, {"width", 1024}, {"height", 768} };

        if (figmaFileJson.contains("document") && figmaFileJson["document"].contains("children")) {
            auto pages = figmaFileJson["document"]["children"];
            if (!pages.empty() && pages.contains("children")) {
                auto rootLayer = pages["children"];
                
                // Initialize coordinate system at the root bounding frame's absolute geometry locations
                ParentContext rootCtx{ 
                    rootLayer["absoluteBoundingBox"].value("x", 0.0), 
                    rootLayer["absoluteBoundingBox"].value("y", 0.0) 
                };
                frameworkOutput["root"] = NormalizeAndTranslateNode(rootLayer, rootCtx);
            }
        }
        return frameworkOutput;
    }

private:
    std::string ExtractHexColor(const json& fills) {
        if (fills.empty() || !fills.contains("color")) return "#FFFFFF";
        const auto& color = fills["color"];
        float r = color.value("r", 0.0f); float g = color.value("g", 0.0f); float b = color.value("b", 0.0f);
        float a = fills.value("opacity", color.value("a", 1.0f));

        std::stringstream ss;
        ss << "#" << std::hex << std::uppercase << std::setfill('0')
           << std::setw(2) << static_cast<int>(r * 255.0f) << std::setw(2) << static_cast<int>(g * 255.0f)
           << std::setw(2) << static_cast<int>(b * 255.0f) << std::setw(2) << static_cast<int>(a * 255.0f);
        return ss.str();
    }

    json NormalizeAndTranslateNode(const json& node, const ParentContext& ctx) {
        std::string type = node.value("type", "");
        std::string name = node.value("name", "unnamed");
        std::string trackingName = name;
        std::transform(trackingName.begin(), trackingName.end(), trackingName.begin(), ::tolower);

        json viewNode = json::object();
        viewNode["id"] = name;

        // Fetch spatial properties safely
        double globalX = 0.0; double globalY = 0.0; double width = 0.0; double height = 0.0;
        if (node.contains("absoluteBoundingBox") && !node["absoluteBoundingBox"].is_null()) {
            const auto& box = node["absoluteBoundingBox"];
            globalX = box.value("x", 0.0); globalY = box.value("y", 0.0);
            width = box.value("width", 0.0); height = box.value("height", 0.0);
        }

        viewNode["localX"] = globalX - ctx.globalX;
        viewNode["localY"] = globalY - ctx.globalY;
        viewNode["width"] = width;
        viewNode["height"] = height;
        viewNode["flexGrow"] = (node.value("layoutGrow", 0.0) > 0.0) ? 1 : 0;

        // 1. Structural Reducer Pass (Compound Control Detections)
        if ((type == "FRAME" || type == "GROUP") && trackingName.rfind("btn_", 0) == 0) {
            viewNode["type"] = "Button";
            if (node.contains("children")) {
                for (const auto& child : node["children"]) {
                    if (child.value("type", "") == "TEXT") {
                        viewNode["text"] = child.value("characters", "");
                        viewNode["font"] = { {"family", child["style"].value("fontFamily", "Inter")}, {"size", child["style"].value("fontSize", 14.0)} };
                    }
                    else if (child.value("type", "") == "RECTANGLE") {
                        if (child.contains("cornerRadius")) viewNode["cornerRadius"] = child["cornerRadius"];
                        if (child.contains("fills")) viewNode["backgroundColor"] = ExtractHexColor(child["fills"]);
                    }
                }
            }
            return viewNode;
        }

        // 2. Framework Layout View Directives Configuration Pass
        if (type == "FRAME" || type == "GROUP") {
            if (node.contains("layoutMode")) {
                std::string mode = node["layoutMode"];
                viewNode["type"] = (mode == "GRID") ? "GridLayoutView" : "FlexLayoutView";
                viewNode["layout"] = {
                    {"direction", (mode == "VERTICAL") ? "column" : "row"},
                    {"gap", node.value("itemSpacing", 0.0)},
                    {"padding", node.value("paddingTop", 0.0)}
                };
            } else {
                viewNode["type"] = "AbsoluteContainer";
            }

            ParentContext currentContext{ globalX, globalY };
            viewNode["children"] = json::array();
            if (node.contains("children")) {
                for (const auto& child : node["children"]) {
                    std::string childType = child.value("type", "");
                    // Discard structural shapes parsed by lookahead rules
                    if (childType == "RECTANGLE" && trackingName.rfind("btn_", 0) == 0) continue;
                    viewNode["children"].push_back(NormalizeAndTranslateNode(child, currentContext));
                }
            }
            return viewNode;
        }

        if (type == "TEXT") {
            viewNode["type"] = "TextView";
            viewNode["text"] = node.value("characters", "");
            return viewNode;
        }

        viewNode["type"] = "GraphicView";
        return viewNode;
    }
};
```

### B. C++ Runtime Hit-Testing Strategy
Because you use a single `HWND`, mouse interactions (`WM_LBUTTONDOWN`, `WM_MOUSEMOVE`) must be manually dispatched down the parsed UI tree. Use this function at runtime to run hit-testing on the calculated structural configurations:

```cpp
struct UIRect { double x, y, w, h; };

struct FrameworkNode {
    std::string id;
    std::string type;
    UIRect computedBounds; // Assigned dynamically by your internal Flex/Grid layout solver
    std::vector<FrameworkNode> children;
};

// Returns a pointer to the deepest element intersecting the mouse position coordinates
FrameworkNode* HitTestFrameworkNode(FrameworkNode* currentNode, double mouseX, double mouseY) {
    if (!currentNode) return nullptr;

    // Check if mouse point hits the bounding region of the current element
    const auto& bounds = currentNode->computedBounds;
    bool inside = (mouseX >= bounds.x && mouseX <= (bounds.x + bounds.w) &&
                   mouseY >= bounds.y && mouseY <= (bounds.y + bounds.h));

    if (!inside) return nullptr;

    // Reverse iterate children so elements painted on top take input priority
    for (auto it = currentNode->children.rbegin(); it != currentNode->children.rend(); ++it) {
        FrameworkNode* hitChild = HitTestFrameworkNode(&(*it), mouseX, mouseY);
        if (hitChild != nullptr) {
            return hitChild; // Target leaf node intercepted successfully
        }
    }

    return currentNode; // No specific interactive subview matched, target container level node instead
}
```

---

## 5. Verification Checkpoints for Claude Code
- [ ] Ensure that layout properties like `gap` and `padding` extract to safe default primitives (`0.0`) when fields are absent from simple Figma frame scopes.
- [ ] Confirm that hex strings produced via pixel array channel math match standard layout inputs (`#RRGGBBAA`) required by Blend2D object initializers.
- [ ] Ensure coordinate spaces resolve to `0.0` at the root window boundaries during local geometric translation processes.