# Plan: Unified Figma-to-Win32/Blend2D Layout Framework Pipeline

This specification outlines the architecture, rules, schemas, and code implementations needed to build a complete design-to-code pipeline. The engine converts raw Figma REST API JSON payloads into a streamlined, decoupled runtime configuration, which is loaded and rendered by a single-root Win32 application utilizing Blend2D.

---

## 1. Architectural Architecture & Data Flow

The translation and execution ecosystem is split cleanly into two distinct phases: **The Compiler Pipeline (A)** and **The C++ Runtime Layout Engine (B)**.

Use code with caution.PHASE A: THE COMPILER / TRANSLATION PIPELINE[ Figma API JSON ] ??> [ Component / Variant Property Reducer ] ??> [ Coordinate Space Normalizer ] ??> [ Output JSON5 ]PHASE B: THE C++ RUNTIME FRAMEWORK PIPELINE[ Read JSON5 ] ??> [ C++ In-Memory Node Tree ] ??> [ Font & Styling Layout Solver ] ??> [ Blend2D Canvas Paint ]
### Core Architecture Principles:
1.  **Single Root HWND:** All rendering is driven through a single native window handling the `WM_PAINT` message. Legacy Win32 children (`WC_BUTTON`, etc.) are entirely bypassed.
2.  **Decoupled Layout State:** Layouts are represented by data objects. Visual modifications do not require binary recompilation.
3.  **True Component Normalization:** Rather than depending on brittle string prefix checks (like `btn_`), the system natively processes Figma `componentProperties` and `variantOptions` to map design library definitions to system framework classes.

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
        id: "primary_action_btn",
        variant: "Primary",
        localX: 20.0,
        localY: 40.0,
        width: 200,
        height: 48,
        text: "Submit",
        cornerRadius: 8.0,
        backgroundColor: "#2563EBFF",
        font: { family: "Inter", size: 14, weight: 600, assetPath: "fonts/Inter-600.ttf" },
        flexGrow: 0,
        disabled: false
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
    \[\text{localX}_{\text{child}} = \text{globalX}_{\text{child}} - \text{globalX}_{\text{parent}}\]
    \[\text{localY}_{\text{child}} = \text{globalY}_{\text{child}} - \text{globalY}_{\text{parent}}\]

### B. Font Asset Mapping & Google Fonts Ingestion
When a `TEXT` node is encountered, its typography metadata is used to build a cross-platform asset path.
1.  **Metric Matching:** The compiler scans the text node's `style` object for `fontFamily` and `fontWeight`.
2.  **Asset Generation Check:** If a font belongs to the Google Fonts family, the path is structured as `"fonts/FontName-Weight.ttf"`.
3.  **Local Sync Blueprint:** The compiler flags this font asset for programmatic local fetching if it does not yet exist in the runtime distribution cache directory.

### C. True Component Instance Extraction
When a node of type `INSTANCE` is parsed, the engine bypasses visual child-shape scraping and reads the `componentProperties` block natively.
*   **Property Mapping:** Figma properties structured as `Label#12:3` or `Disabled#12:4` are normalized. The unique node hash suffixes are stripped to isolate keys like `text`, `variant`, and `disabled` for the framework runtime.

---

## 4. Source Implementation Stubs

### A. The Typography Asset Manager (`font_manager.hpp`)
```cpp
#pragma once
#include <string>
#include <unordered_map>
#include <filesystem>
#include <iostream>

class FontAssetRegistry {
public:
    static FontAssetRegistry& GetInstance() {
        static FontAssetRegistry instance;
        return instance;
    }

    // Resolves structural design typography requests into verified localized font assets
    std::string ResolveFontAsset(const std::string& family, int weight) {
        std::string assetKey = family + "-" + std::to_string(weight);
        std::string localizedPath = "fonts/" + assetKey + ".ttf";

        // If the localized asset path is missing, simulate pulling from Google Fonts CDN
        if (!std::filesystem::exists(localizedPath)) {
            TriggerFontAssetDownload(family, weight, localizedPath);
        }

        return localizedPath;
    }

private:
    FontAssetRegistry() { std::filesystem::create_directories("fonts"); }

    void TriggerFontAssetDownload(const std::string& family, int weight, const std::string& destination) {
        std::cout << "[Font Registry] Downloading font from Google Fonts CDN: " 
                  << family << " (Weight: " << weight << ") -> " << destination << std::endl;
        
        // In actual implementation, embed an HTTP client call (e.g., cURL/cpp-httplib) 
        // targeting: https://googleapis.com
        // For fallback safety, create a basic blank file or load a system serif asset
        std::ofstream fallback(destination);
        fallback << "MOCK FONT DATA"; 
    }
};
```

### B. Advanced Component Parser Engine (`advanced_compiler.hpp`)
```cpp
#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include <algorithm>
#include "font_manager.hpp"

using json = nlohmann::json;

class AdvancedLayoutCompiler {
private:
    // Helper to sanitize Figma hash identifiers (e.g., "Label#5612:12" -> "label")
    std::string SanitizePropertyName(const std::string& rawKey) {
        std::string cleanKey = rawKey;
        size_t hashPos = cleanKey.find('#');
        if (hashPos != std::string::npos) {
            cleanKey = cleanKey.substr(0, hashPos);
        }
        std::transform(cleanKey.begin(), cleanKey.end(), cleanKey.begin(), ::tolower);
        return cleanKey;
    }

public:
    json ProcessInstanceNode(const json& node, double localX, double localY) {
        json viewNode = json::object();
        viewNode["id"] = node.value("name", "component_instance");
        viewNode["localX"] = localX;
        viewNode["localY"] = localY;
        viewNode["width"] = node["absoluteBoundingBox"].value("width", 0.0);
        viewNode["height"] = node["absoluteBoundingBox"].value("height", 0.0);

        // Fallback default assignments
        viewNode["type"] = "Container";
        viewNode["disabled"] = false;

        // Extract Native Figma Component Properties
        if (node.contains("componentProperties") && !node["componentProperties"].is_null()) {
            const auto& props = node["componentProperties"];
            for (auto& [rawKey, propData] : props.items()) {
                std::string cleanKey = SanitizePropertyName(rawKey);
                std::string type = propData.value("type", "TEXT");
                
                // Route property types directly to configuration primitives
                if (cleanKey == "type" || cleanKey == "variant") {
                    viewNode["type"] = propData.value("value", "Container");
                    viewNode["variant"] = propData.value("value", "Default");
                } 
                else if (cleanKey == "label" || cleanKey == "text") {
                    viewNode["text"] = propData.value("value", "");
                } 
                else if (cleanKey == "disabled" && type == "BOOLEAN") {
                    viewNode["disabled"] = propData.value("value", false);
                }
            }
        }
        return viewNode;
    }
};
```

### C. Runtime Blend2D Typography Painting Loop (`runtime_renderer.hpp`)
```cpp
#pragma once
#include <blend2d.h>
#include <nlohmann/json.hpp>
#include <iostream>

using json = nlohmann::json;

class FrameworkRuntimeRenderer {
public:
    void RenderTextNode(BLContext& ctx, const json& viewNode, double absoluteX, double absoluteY) {
        if (!viewNode.contains("text") || viewNode["text"].get<std::string>().empty()) return;

        std::string message = viewNode["text"];
        std::string fontPath = "fonts/Inter-400.ttf"; // Standard fallback

        // Target assigned font configuration properties compiled from step 3-B
        if (viewNode.contains("font") && viewNode["font"].contains("assetPath")) {
            fontPath = viewNode["font"]["assetPath"].get<std::string>();
        }

        BLFontFace face;
        BLResult err = face.createFromFile(fontPath.c_str());
        
        if (err != BL_SUCCESS) {
            std::cerr << "[Blend2D Runtime] Font file failed to initialize: " << fontPath << std::endl;
            return;
        }

        BLFont font;
        double fontSize = (viewNode.contains("font") && viewNode["font"].contains("size")) 
                          ? viewNode["font"]["size"].get<double>() : 14.0;
        font.createFromFace(face, static_cast<float>(fontSize));

        ctx.save();
        ctx.setFillStyle(BLRgba32(0xFFFFFFFF)); // Dynamic binding required here for hex colors
        ctx.fillText(BLPoint(absoluteX, absoluteY + fontSize), font, message.c_str());
        ctx.restore();
    }
};
```

---

## 5. Verification Checkpoints for Claude Code
- [ ] Confirm the typography mapping cleanly falls back to standard system sans-serif weights if an unexpected internet disconnection stops the local initialization fetch.
- [ ] Ensure hash stripping filters clean complex multiple variant combinations safely (e.g., `State#3:1=Hover` maps keys correctly to `state`).
