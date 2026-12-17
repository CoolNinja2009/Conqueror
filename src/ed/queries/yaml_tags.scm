; Conqueror: symbols of a YAML document. Each key of the top-level mapping is a symbol.
; @name is the key, and @definition.key is the whole pair.

(stream
  (document
    (block_node
      (block_mapping
        (block_mapping_pair
          key: (_) @name) @definition.key))))
