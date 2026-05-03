vim9script

# Markdown-like syntax for Watchtower result window

if exists("b:current_syntax")
    finish
endif

# Headers
syntax match watchtowerH1 "^# .*"
syntax match watchtowerH2 "^## .*"
syntax match watchtowerH3 "^### .*"

# Bold **text**
syntax region watchtowerBold start="\*\*" end="\*\*" keepend

# Italic *text*
syntax region watchtowerItalic start="\*" end="\*" skip="\*\*" keepend

# Inline code `code`
syntax region watchtowerCode start="`" end="`" keepend

# Code blocks ```...```
syntax region watchtowerCodeBlock start="^```" end="^```" keepend

# List items
syntax match watchtowerList "^\s*[-*+] \?.*"

# Separator line
syntax match watchtowerSep "^---\+"

# Highlight links
highlight default link watchtowerH1 Title
highlight default link watchtowerH2 Title
highlight default link watchtowerH3 Title
highlight default link watchtowerBold Bold
highlight default link watchtowerItalic Italic
highlight default link watchtowerCode String
highlight default link watchtowerCodeBlock String
highlight default link watchtowerList Identifier
highlight default link watchtowerSep Comment

b:current_syntax = "watchtower"
