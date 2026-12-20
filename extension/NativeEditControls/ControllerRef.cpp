#include "ControllerRef.h"

#include <lex/json5_edit.h>
#include <lex/json5_parser.h>

#include "TextEncoding.h"

namespace CodeToolsVsix
{
    namespace
    {
        const lex::json5::ASTNode* rootObject(const lex::json5::ParseResult& parsed)
        {
            return parsed.root && parsed.errors.empty() && parsed.root->type == lex::json5::ASTNodeType::Object
                ? parsed.root.get() : nullptr;
        }

        const lex::json5::ASTNode* propertyNamed(const lex::json5::ASTNode& object, const wchar_t* key)
        {
            for (const lex::json5::ASTNodePtr& child : object.children())
            {
                if (child->type == lex::json5::ASTNodeType::Property && child->key == key)
                {
                    return child.get();
                }
            }
            return nullptr;
        }

        bool stringValue(const lex::json5::ASTNode* property, std::string& out)
        {
            const lex::json5::ASTNode* value = property != nullptr ? property->valueNode() : nullptr;
            if (value == nullptr || value->type != lex::json5::ASTNodeType::Primitive ||
                value->primitive != lex::json5::PrimitiveKind::String)
            {
                return false;
            }
            out = wideToUtf8(lex::json5::decodeString(value->text()));
            return true;
        }
    }

    bool readLegacyControllerKey(const std::string& newuiText, LegacyControllerKey& out)
    {
        const lex::json5::ParseResult parsed = lex::json5::parse(utf8ToWide(newuiText));
        const lex::json5::ASTNode* root = rootObject(parsed);
        const lex::json5::ASTNode* key = root != nullptr ? propertyNamed(*root, L"controller") : nullptr;
        const lex::json5::ASTNode* value = key != nullptr ? key->valueNode() : nullptr;
        if (value == nullptr || value->type != lex::json5::ASTNodeType::Object)
        {
            return false;
        }
        LegacyControllerKey found;
        if (!stringValue(propertyNamed(*value, L"class"), found.className) || found.className.empty())
        {
            return false;
        }
        stringValue(propertyNamed(*value, L"header"), found.header);
        out = std::move(found);
        return true;
    }

    std::string withoutLegacyControllerKey(const std::string& newuiText)
    {
        const std::optional<std::wstring> removed = lex::json5::removeValue(utf8ToWide(newuiText), { L"controller" });
        return removed ? wideToUtf8(*removed) : newuiText;
    }
}
