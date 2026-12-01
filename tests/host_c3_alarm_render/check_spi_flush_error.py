#!/usr/bin/env python3
"""Insert the actual prepared esp_lvgl_port 2.9.0 functions into the host fixture."""
from pathlib import Path
import re
import sys


def production_function(source: str, name: str) -> str:
    matches = re.findall(rf"^static [\w *]+\b{name}\([^;]*?\)\s*\{{[\s\S]*?^\}}",
                         source, re.MULTILINE)
    if len(matches) != 1:
        raise ValueError(f"Expected exactly one prepared production function: {name}")
    return matches[0]


port, fixture = map(Path, sys.argv[1:])
source = port.read_text()
body = "\n\n".join(production_function(source, name) for name in
                 ("lvgl_port_flush_io_ready_callback", "lvgl_port_flush_callback",
                  "lvgl_port_display_invalidate_callback"))
contexts = re.findall(r"^typedef struct \{[\s\S]*?^} lvgl_port_display_ctx_t;", source, re.MULTILINE)
if len(contexts) != 1:
    raise ValueError("Expected the actual prepared display context definition")
marker = "/* INSERT PREPARED PORT FUNCTIONS */"
template = fixture.read_text()
context_marker = "/* INSERT PREPARED PORT CONTEXT */"
if template.count(context_marker) != 1:
    raise ValueError("Host context insertion marker differs")
template = template.replace(context_marker, contexts[0])
if template.count(marker) != 1:
    raise ValueError("Host insertion marker differs")
sys.stdout.write(template.replace(marker, body))
