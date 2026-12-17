; Conqueror: symbols of a JSON document. Each key of the top-level object is a symbol.
; @name is the key text without the quotes, and @definition.key is the whole pair.

(document
  (object
    (pair
      key: (string
        (string_content) @name)) @definition.key))
