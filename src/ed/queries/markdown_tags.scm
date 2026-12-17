; Conqueror: symbols of a Markdown document (the block grammar). Each heading is a symbol.
; @name is the heading text, and @definition.heading is the whole heading.

(atx_heading
  heading_content: (inline) @name) @definition.heading

(setext_heading
  heading_content: (paragraph) @name) @definition.heading
