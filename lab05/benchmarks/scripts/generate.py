#!/usr/bin/env python3
"""Generate source-derived experimental controls, failing on anchor drift."""
import argparse
from pathlib import Path


def once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"expected one source anchor: {old!r}")
    return text.replace(old, new, 1)


def write(path, text):
    if not path.exists() or path.read_text() != text:
        path.write_text(text)


def generate(lab, out):
    out.mkdir(parents=True, exist_ok=True)
    basic = (lab / "ring_queue/lock_free_SPSC_queue.hpp").read_text()
    padded = basic.replace("SPSCRingQueue", "PaddedSPSC")
    for name in ("read_", "write_"):
        anchor = f"    std::atomic<std::size_t>{name}{{0}};"
        padded = once(padded, anchor, "    alignas(64)" + anchor[3:])
    write(out / "padded_spsc.hpp", padded)
    cas = (lab / "ring_queue/MPMC_queue.hpp").read_text()
    for name in ("read", "write"):
        anchor = (f"if({name}_.compare_exchange_strong({name},{name}+1,\n"
                  "                    std::memory_order_relaxed))")
        cas = once(cas, anchor,
                   f"if(bench::record_cas({name}_.compare_exchange_strong({name},{name}+1,\n"
                   "                    std::memory_order_relaxed)))")
    (out / "cas").mkdir(exist_ok=True)
    write(out / "cas" / "MPMC_queue.hpp", cas)
    original = (lab / "stack/retired_list.hpp").read_text()
    for policy in ("every", "2H", "4H", "8H"):
        for trace in (False, True):
            target = out / (policy + ("-trace" if trace else ""))
            target.mkdir(exist_ok=True)
            source = original
            if policy in ("4H", "8H"):
                source = once(source, "reclaim_threshold=2*max_hazards",
                              f"reclaim_threshold={policy[0]}*max_hazards")
            if policy == "every":
                source = once(source, "        if(buffer.size_==reclaim_threshold)",
                              "        if(buffer.size_!=0)")
            if trace:
                source = once(source, '#include"hazard_pointer.hpp"',
                              '#include"hazard_pointer.hpp"\n#include"reclaim_metrics.hpp"')
                source = once(source, "        std::array<const void*,max_hazards> hazards{};",
                              "        const auto scan_started=bench::Clock::now();\n"
                              "        const auto scan_before=buffer.size_;\n"
                              "        std::array<const void*,max_hazards> hazards{};")
                source = once(source, "        buffer.size_=kept;",
                              "        buffer.size_=kept;\n"
                              "        bench::reclaim.scanned(scan_started,scan_before,kept);")
                source = once(source, "        buffer.nodes_[buffer.size_++]=ptr;",
                              "        buffer.nodes_[buffer.size_++]=ptr;\n"
                              "        bench::reclaim.retired_one(buffer.size_);")
                source = once(source, "        for(auto& buffer:buffers_)\n        {",
                              "        for(auto& buffer:buffers_)\n        {\n"
                              "            bench::reclaim.cleaned+=buffer.size_;")
            write(target / "retired_list.hpp", source)
            for folder, filename in (("stack", "retired_treiber_stack.hpp"),
                                     ("linked_queue", "hazard_queue.hpp")):
                text = (lab / folder / filename).read_text()
                write(target / filename, text)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lab", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    generate(args.lab, args.output)
