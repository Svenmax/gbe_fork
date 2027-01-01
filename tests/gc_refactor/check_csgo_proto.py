"""Compare the vendored classic GC declarations to a local Svenmax/csgo_gc checkout."""

import argparse
import re
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
PROTO = ROOT / "dll/gc_csgo/csgo_gcmessages.proto"


def definitions(source):
    # Both projects put top-level closing braces in column zero. Preserve nested
    # types, options, field numbers and signed/unsigned/fixed-width encodings.
    pattern = r"^(?:enum|message) (\w+)\s*\{.*?^\}"
    return {
        match[1]: re.sub(r"\s+", "", re.sub(r"//[^\n]*", "", match[0]))
        for match in re.finditer(pattern, source, re.MULTILINE | re.DOTALL)
    }


def message_ids(source):
    return dict(re.findall(r"\b(k_E\w+)\s*=\s*(\d+)\s*;", source))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("upstream", type=Path, nargs="?", default=ROOT.parent / "csgo_gc")
    upstream = parser.parse_args().upstream
    source = "\n".join(p.read_text(encoding="utf8") for p in sorted((upstream / "protobufs").glob("*.proto")))
    reference = definitions(source)
    # The upstream client declares additional hello IDs outside its .proto files.
    reference_ids = message_ids(source + "\n" + (upstream / "csgo_gc/gc_client.cpp").read_text(encoding="utf8"))
    local = definitions(PROTO.read_text(encoding="utf8"))
    del local["InventorySession"]  # Private GBE LAN transport
    ids = message_ids(local.pop("ECsgoGCMsg"))
    mismatches = [name for name in local if local[name] != reference.get(name)]
    mismatches.extend(name for name in ids if ids[name] != reference_ids.get(name))
    if len(local) != 53 or len(ids) != 43 or mismatches:
        raise SystemExit(f"Unexpected GC schema ({len(local)} definitions, {len(ids)} IDs): {mismatches}")
    print(f"[PASS] {len(local)} upstream message/enum definitions, {len(ids)} routing IDs")


if __name__ == "__main__":
    main()
