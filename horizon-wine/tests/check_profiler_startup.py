#!/usr/bin/env python3
"""Keep optional profiling out of the target PE mapping/startup critical path."""
from pathlib import Path

root = Path(__file__).resolve().parents[2]
source = (root / "horizon-wine/source/runtime.c").read_text(encoding="utf-8")

image_map = source.index("status = map_pe_image( target, &module, &view_size );")
image_ready = source.index("main_module = module;", image_map)
process_init = source.index("status = runtime_init_process_done( NULL );", image_ready)
profile_enable = source.index("horizon_server_profile_enabled = runtime_profile;")
sampler_start = source.index("wine_nx_profile_start();")

assert image_map < image_ready < process_init < profile_enable < sampler_start
assert source.count("horizon_server_profile_enabled = runtime_profile;") == 1
assert source.count("wine_nx_profile_start();") == 1

print("profiler startup: PE mapping and process initialization finish before profiling")
