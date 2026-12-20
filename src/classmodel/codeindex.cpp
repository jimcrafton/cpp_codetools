#include "classmodel/codeindex.h"

namespace classmodel {

CodeDeclaration CodeIndex::enclosing(const std::string& file, std::size_t offset) const {
    CodeDeclaration best;
    std::size_t bestSize = 0;
    for (const CodeDeclaration& d : declarationsIn(file)) {
        if (d.kind != DeclarationKind::Type && d.kind != DeclarationKind::Method && d.kind != DeclarationKind::Function) {
            continue;
        }
        if (d.endOffset <= d.startOffset || offset < d.startOffset || offset >= d.endOffset) {
            continue;
        }
        const std::size_t size = d.endOffset - d.startOffset;
        if (best.id.empty() || size < bestSize) {
            best = d;
            bestSize = size;
        }
    }
    return best;
}

} // namespace classmodel
