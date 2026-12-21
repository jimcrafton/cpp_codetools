#pragma once

#include "highlight.h"

namespace lex {

// bob highlighting over BobLexer. Beyond the TokenClass styles: keyword selector parts (at:) and a message's selector
// are Function; a contextual word (class, record, enum, extends, type, msg, public, private, module, import, ...) is
// Keyword where it starts a declaration; the name it declares, the names after inherits / implements and after ->, and
// a parameter's type in a msg line are Type; @[ ], and each attribute's name, are Preprocessor.
const Language& bobLanguage();

}  // namespace lex
