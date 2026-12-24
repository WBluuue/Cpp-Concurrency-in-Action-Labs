#!/usr/bin/env python3
"""Freeze and execute Lab05 cases; write all outcomes, including failures."""
import argparse
import csv
from datetime import datetime, timezone
import gzip
import hashlib
import json
import math
import os
from pathlib import Path
import random
import shlex
import shutil
import subprocess
import time

BENCH = Path(__file__).resolve().parents[1]
LAB = BENCH.parent
ROOT = LAB.parent
SPSC = ("basic_spsc", "padded_spsc", "cached_spsc")
HP = ("retired_stack", "hazard_queue")
SERIAL_OR_PUSH = ("treiber", "michael_scott")
MULTI = ("mutex_stack", "retired_stack", "single_queue", "two_queue",
         "hazard_queue", "mutex_ring", "mpmc_ring")
IMPLEMENTATIONS = (*MULTI, *SERIAL_OR_PUSH, *SPSC)
COUNTERS = ("wall_ns,pushes,pops,push_fail,pop_fail,validation_ns,cleanup_ns,voluntary_cs,"
            "involuntary_cs,object_bytes,slot_bytes,node_bytes,retired,reclaimed,scans,"
            "cleaned,validation_pending,allocator_free_before,allocator_free_after,"
            "allocator_arena_before,allocator_arena_after,cpu_observed").split(",")
CLOCK_SEED = 20261224
TIMEOUT = 90
GROUPS = {
    "core": ("cpu_core/cycles/u", "cpu_core/instructions/u"),
    "cache": ("cpu_core/longest_lat_cache.reference/u", "cpu_core/longest_lat_cache.miss/u"),
    "l1": ("cpu_core/mem_load_retired.l1_hit/u", "cpu_core/mem_load_retired.l1_miss/u"),
    "tlb": ("cpu_core/dtlb_load_misses.walk_completed/u", "cpu_core/dtlb_store_misses.walk_completed/u"),
    "branches": ("cpu_core/branches/u", "cpu_core/branch-misses/u"),
    "software": ("context-switches:u", "cpu-migrations:u", "page-faults:u"),
}


def invoke(argv, timeout=TIMEOUT, cwd=ROOT):
    try:
        p = subprocess.run(list(map(str, argv)), cwd=cwd, capture_output=True, text=True,
                           env=dict(os.environ, LC_ALL="C"), timeout=timeout)
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired as e:
        return 124, (e.stdout or b"").decode(errors="replace"), (e.stderr or b"").decode(errors="replace")
    except OSError as e:
        return 127, "", str(e)


def csv_row(path, row):
    header = not path.exists()
    with path.open("a", newline="") as stream:
        w = csv.DictWriter(stream, row.keys(), lineterminator="\n")
        if header:
            w.writeheader()
        w.writerow(row)


def topology():
    allowed = os.sched_getaffinity(0)
    p_file = Path("/sys/bus/event_source/devices/cpu_core/cpus")
    p_set = set()
    if p_file.exists():
        for chunk in p_file.read_text().strip().split(","):
            lo, _, hi = chunk.partition("-")
            p_set.update(range(int(lo), int(hi or lo)+1))
    code, raw, error = invoke(["lscpu", "-b", "-p=CPU,CORE,SOCKET,NODE"])
    if code:
        raise ValueError(error)
    groups = {}
    for line in raw.splitlines():
        if line.startswith("#"):
            continue
        cpu, core, socket, node = map(int, line.split(","))
        if cpu in allowed:
            groups.setdefault((node,socket,core), []).append(cpu)
    if not groups:
        raise ValueError("no permitted physical cores")
    # Choose the NUMA node with the most permitted physical cores.
    node = max({k[0] for k in groups}, key=lambda n: sum(k[0]==n for k in groups))
    ordered = sorted((g for k,g in groups.items() if k[0]==node),
                     key=lambda g:(not bool(p_set.intersection(g)), min(g)))
    smt = next((sorted(g)[:2] for g in ordered if len(g)>=2), [])
    primary = [min(g) for g in ordered]
    return primary, smt, p_set, dict(allowed=sorted(allowed), primary=primary, smt=smt,
                                    numa_node=node, groups={"/".join(map(str,k)):v for k,v in groups.items()})


def matrix(primary, smt):
    cases = []
    def add(group, impl, mode, p, c, n=65536, capacity=4096, batch=1024, payload=8,
            layout="physical", variant="2H", tag="", latency=False, perf="", trace=False):
        w=p+c
        if layout=="physical": cpus=primary[:w]
        elif layout=="single": cpus=primary[:1]*w
        elif layout=="oversub": cpus=[primary[i%max(1,w//2)] for i in range(w)] if len(primary)>=max(1,w//2) else []
        elif layout=="smt": cpus=smt[:w]
        elif layout=="unpinned": cpus=[-1]*w
        else: raise ValueError(layout)
        if mode in ("push", "pop"):
            capacity=max(capacity,1<<(n-1).bit_length())
        if mode!="transfer" and mode!="burst":
            batch=1
        if not (impl.endswith("_ring") or impl.endswith("_spsc")):
            capacity=0
        cases.append(dict(case=f"{group}-{len(cases)+1:03}", group=group, impl=impl, mode=mode,
                          p=p,c=c,items=n,capacity=capacity,batch=batch,payload=payload,
                          layout=layout,cpus=",".join(map(str,cpus)),policy=variant,tag=tag,
                          latency=int(latency),perf=perf,trace=int(trace),
                          skip="" if len(cpus)==w else "insufficient eligible CPUs for layout"))

    for impl in IMPLEMENTATIONS:
        for mode in ("push","pop"):
            for workers in (1,4):
                if workers>1 and (impl in SPSC or (mode=="pop" and impl in SERIAL_OR_PUSH)):
                    continue
                add("B1",impl,mode,workers if mode=="push" else 0,workers if mode=="pop" else 0,n=131072,
                    latency=workers==1,perf="core")
            if impl in ("mutex_stack","retired_stack","single_queue","hazard_queue","cached_spsc","mpmc_ring"):
                add("B1",impl,mode,int(mode=="push"),int(mode=="pop"),n=131072,payload=64,perf="core")
    for impl in IMPLEMENTATIONS:
        for w in ((1,2,4) if impl in MULTI else (1,)):
            add("B2",impl,"mix",w,0,n=131072,latency=impl in ("retired_stack","hazard_queue") and w==4)
    models=((1,1),(1,2),(1,4),(2,1),(4,1),(2,2),(4,4),(8,8))
    for impl in (*MULTI,*SPSC):
        for p,c in (models if impl in MULTI else ((1,1),)):
            add("B3",impl,"transfer",p,c,latency=impl=="mpmc_ring" or (p,c) in ((1,1),(4,4)))
    for impl in IMPLEMENTATIONS:
        for batch in (1,8,64,256,1024):
            for mode in (("burst",) if impl in SERIAL_OR_PUSH else ("burst","transfer")):
                add("B4",impl,mode,1,int(mode=="transfer"),n=32768,batch=batch,
                    latency=impl in ("retired_stack","hazard_queue","cached_spsc","mpmc_ring"))
    for impl in SPSC:
        for payload in (8,64,256):
            for kib in (16,256,4096,16384,65536):
                # optional<T> has an 8-byte engagement/padding overhead here.
                # The runner validates the actual slot size from each measurement.
                target=kib*1024
                capacity=1<<round(math.log2(target/(payload+8)))
                n=max(65536,capacity)
                focus=payload in (8,64) and kib in (16,4096,65536)
                add("B5",impl,"transfer",1,1,n,capacity,min(1024,capacity),payload,
                    tag=f"{kib}KiB",perf="core;cache;l1;tlb;branches" if focus else "")
        for kib in (4096,65536):
            capacity=1<<round(math.log2(kib*1024/72))
            add("B5",impl,"burst",1,0,capacity,capacity,capacity//2,64,
                tag=f"{kib}KiB deep",perf="core;cache;tlb")
    for impl in (*HP,"mutex_stack","single_queue"):
        for policy in (("every","2H","4H","8H") if impl in HP else ("2H",)):
            add("B6",impl,"pop",0,1,131072,variant=policy,trace=True)
    affinity=("single","smt","physical","oversub","unpinned")
    for impl in ("mutex_stack","hazard_queue","mpmc_ring",*SPSC):
        for layout in affinity:
            if layout!="oversub":
                add("B7",impl,"transfer",1,1,32768,layout=layout,tag="churn 1P1C",
                    latency=True,perf="software")
            if impl in ("mutex_stack","hazard_queue","mpmc_ring") and layout!="smt":
                add("B7",impl,"transfer",2,2,32768,layout=layout,tag="churn 2P2C",latency=True,perf="software")
    for layout in ("single","physical","oversub","unpinned"):
        for impl,mode,p,c in (("mutex_stack","push",4,0),("hazard_queue","pop",0,4),
                              ("mpmc_ring","mix",4,0)):
            add("B7",impl,mode,p,c,32768,layout=layout,tag=f"{mode} 4W",latency=True,perf="software")
    for layout in ("single","smt","physical","unpinned"):
        add("B7","cached_spsc","transfer",1,1,32768,batch=64,layout=layout,
            tag="burst 64",latency=True,perf="software")
    return cases


def command_for(build, case, samples="-", trace="-", instrument=False, items=None):
    policy=case["policy"]
    exe=("lab05_trace_"+policy if instrument else
         "lab05_bench" if policy=="2H" else "lab05_bench_"+policy)
    return [build/"benchmarks"/exe, case["impl"],case["mode"],items or case["items"],
            case["p"],case["c"],case["capacity"],case["batch"],case["payload"],
            samples,trace,*case["cpus"].split(",")]


def failure(out, case, phase, repeat, code, reason):
    csv_row(out/"failures.csv",dict(case=case,phase=phase,repeat=repeat,exit_code=code,reason=reason[:2500]))


def measurement(case, raw, items):
    values=next(csv.reader([raw.strip()]))
    if len(values)!=len(COUNTERS):
        raise ValueError(f"invalid benchmark output {raw!r}")
    result={k:int(v) if k!="cpu_observed" else v for k,v in zip(COUNTERS,values)}
    mode=case["mode"]
    if (result["wall_ns"]<=0 or result["pushes"]!=(0 if mode=="pop" else items)
            or result["pops"]!=(0 if mode=="push" else items)):
        raise ValueError("unexpected work or timing")
    for cpu,observed in zip(case["cpus"].split(","),result["cpu_observed"].split(";"),strict=True):
        if cpu!="-1" and observed!=f"{cpu}:{cpu}":
            raise ValueError("worker CPU mismatch")
    ops=result["pushes"]+result["pops"]
    result.update(ops=ops,ops_s=ops*1e9/result["wall_ns"],
                  items_s=items*1e9/result["wall_ns"],
                  transferred_items=items if mode in ("mix","transfer","burst") else 0,
                  attempts_per_op=(ops+result["push_fail"]+result["pop_fail"])/ops,
                  working_set_bytes=result["slot_bytes"]*case["capacity"],
                  context_switches_per_op=(result["voluntary_cs"]+result["involuntary_cs"])/ops)
    if case["group"]=="B5" and result["slot_bytes"]!=case["payload"]+8:
        raise ValueError("B5 slot-size assumption differs on this build")
    return result


def log_command(out, argv, code, err=""):
    with (out/"run.log").open("a") as log:
        print(datetime.now(timezone.utc).isoformat(),code,shlex.join(list(map(str,argv))),file=log)
        if err:
            print(err.rstrip(),file=log)


def record(out, build, case, phase, repeat, *, items=None, instrument=False):
    samples=out/".samples" if phase=="latency" else "-"
    trace=out/".trace" if phase=="trace" else "-"
    token=f"{case['case']},{repeat},"
    argv=command_for(build,case,samples,trace,instrument,items)
    code,raw,err=invoke(argv)
    log_command(out,argv,code,err)
    row=dict(case=case["case"],repeat=repeat,mode=phase,status="ok",exit_code=code,run_items=items or case["items"])
    if code==0:
        try:
            result=measurement(case,raw,items or case["items"])
        except (ValueError,StopIteration) as e:
            code=1; err=str(e)
    if code:
        row.update(status="timeout" if code==124 else "failed",exit_code=code)
        failure(out,case["case"],phase,repeat,code,err or raw or "process failed")
        result=dict.fromkeys(COUNTERS+["ops","ops_s","items_s","transferred_items","attempts_per_op",
                                      "working_set_bytes","context_switches_per_op"],"")
    name={"trace":"reclamation_runs","account":"reclamation_runs","latency":"latency_runs",
          "warmup":"warmups","pilot":"pilot","throughput":"throughput_raw"}[phase]
    csv_row(out/f"{name}.csv",dict(row,**result))
    for path,name,header in (
        (samples,"latency_samples","case,repeat,worker,operation,kind,ns"),
        (trace,"reclamation_trace","case,repeat,worker,record,operation,active,latency_ns,scan_ns,"
                                  "before,after,retired,reclaimed,pending")):
        if path=="-" or not path.exists():
            continue
        if not code:
            output=out/f"{name}.csv.gz"
            new=not output.exists()
            with gzip.open(output,"at",compresslevel=4) as stream, path.open() as source:
                if new: stream.write(header+"\n")
                stream.writelines(token+line for line in source)
        path.unlink()
    return code==0


def perf_arguments(group):
    events=GROUPS[group]
    return "{"+",".join(events)+"}" if group=="core" else ",".join(events)


def parse_perf(raw):
    actual={}
    for line in raw.splitlines():
        fields=line.split(";")
        if len(fields)<5:
            continue
        count,unit,event,enabled,running=fields[:5]
        try:
            ratio=float(running)
            actual[event]=(float(count),unit,enabled,ratio,"ok" if ratio>=85 else "multiplexed_below_85")
        except ValueError:
            actual[event]=("",unit,enabled,running,count or "unavailable")
    return actual


def probe_perf(out, primary):
    if not shutil.which("perf"):
        (out/"perf_probe.txt").write_text("perf not installed\n")
        return {}
    _, events, error=invoke(["perf","list","--no-desc"])
    (out/"perf_list.txt").write_text(events+error)
    supported={}
    with (out/"perf_probe.txt").open("w") as stream:
        for group in GROUPS:
            argv=["perf","stat","-x",";","--no-big-num","-e",perf_arguments(group),"--",
                  "taskset","-c",str(primary[0]),"python3","-c","sum(range(3000000))"]
            code,stdout,stderr=invoke(argv)
            print(shlex.join(argv),code,stderr,file=stream)
            if code==0:
                supported[group]=True
    return supported


def perf_run(out, build, case, repeat, group):
    cpus=sorted(set(map(int,case["cpus"].split(","))))
    argv=["perf","stat","-x",";","--no-big-num","-e",perf_arguments(group),"--"]
    if cpus[0]>=0:
        argv+=["taskset","-c",",".join(map(str,cpus))]
    argv+=command_for(build,case)
    code,raw,events=invoke(argv)
    log_command(out,argv,code)
    target=out/"perf_logs"
    target.mkdir(exist_ok=True)
    (target/f"{case['case']}-{group}-{repeat}.txt").write_text(events+raw)
    if not code:
        try: result=measurement(case,raw,case["items"])
        except (ValueError,StopIteration) as e:
            code=1; events=str(e)
    if code:
        failure(out,case["case"],f"perf:{group}",repeat,code,events)
    counts=parse_perf(events)
    for event in GROUPS[group]:
        count,unit,enabled,percent,status=counts.get(event,("", "", "", "", "missing"))
        if code: status="command_failed"
        if group=="software" and status=="ok" and event in ("context-switches:u","cpu-migrations:u"):
            status="user_filter_excludes_kernel_events"
        csv_row(out/"perf_raw.csv",dict(case=case["case"],repeat=repeat,group=group,event=event,
                                       count=count,unit=unit,runtime_ns=enabled,running_percent=percent,
                                       status=status,ops=result["ops"] if not code else "",
                                       per_op=count/result["ops"] if status=="ok" else ""))


def c2c(out, build, cases):
    candidates=[c for c in cases if c["group"]=="B5" and c["tag"]=="4096KiB" and c["payload"]==8]
    for case in candidates:
        path=out/f"c2c-{case['impl']}.data"
        argv=["perf","c2c","record","-u","-o",path,"--",*command_for(build,case)]
        code,stdout,stderr=invoke(argv)
        log_command(out,argv,code,stderr)
        (out/f"c2c-{case['impl']}-record.txt").write_text(stdout+stderr)
        if code:
            failure(out,case["case"],"c2c",1,code,stderr or "recording failed")
            if path.exists() and path.stat().st_size==0: path.unlink()
            continue
        argv=["perf","c2c","report","--stdio","-i",path]
        code,stdout,stderr=invoke(argv)
        (out/f"c2c-{case['impl']}-report.txt").write_text(stdout+stderr)
        if code: failure(out,case["case"],"c2c-report",1,code,stderr)


def cas_probe(out, build, cases, repeats):
    selected=[c for c in cases if c["group"]=="B7" and c["impl"]=="mpmc_ring" and not c["skip"]]
    if not selected:
        return
    if (out/"cas_raw.csv").exists():
        raise ValueError("CAS diagnostic already exists in the output directory")
    for argv in (["cmake","-S",LAB,"-B",build,"-G","Ninja","-DCMAKE_BUILD_TYPE=Release",
                  "-DLAB05_BUILD_BENCHMARKS=ON","-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"],
                 ["cmake","--build",build,"--target","lab05_cas_probe","--parallel","2"]):
        code,stdout,stderr=invoke(argv,240)
        log_command(out,argv,code,stdout+stderr)
        if code:
            failure(out,"B7","cas-build",0,code,stdout+stderr)
            return
    rng=random.Random(CLOCK_SEED+1)
    for repeat in range(repeats+1):
        order=selected.copy(); rng.shuffle(order)
        for case in order:
            argv=command_for(build,case)
            argv[0]=build/"benchmarks/lab05_cas_probe"
            code,raw,err=invoke(argv)
            log_command(out,argv,code,err)
            if not code:
                try:
                    output=raw.strip().rsplit(",",2)
                    result=measurement(case,output[0],int(case["items"]))
                    attempts,failures=map(int,output[1:])
                    if attempts!=result["ops"]+failures:
                        raise ValueError("CAS counter mismatch")
                except (ValueError,StopIteration) as e:
                    code=1; err=str(e)
            if code:
                failure(out,case["case"],"cas-instrumented",repeat,code,err or raw)
                continue
            csv_row(out/"cas_raw.csv",dict(case=case["case"],repeat=repeat,ops=result["ops"],
                                          api_fail=result["push_fail"]+result["pop_fail"],
                                          cas_attempts=attempts,cas_failures=failures,
                                          cas_failures_per_op=failures/result["ops"]))


def environment(out, build, topo):
    commands=[["git","rev-parse","HEAD"],["git","status","--short","--branch"],
              ["lscpu"],["lscpu","-e"],["lscpu","-C"],["uname","-a"],["cat","/etc/os-release"],
              ["free","-h"],["cat","/proc/self/status"],["g++","--version"],["cmake","--version"],
              ["ldd","--version"],["ldd",build/"benchmarks/lab05_bench"],["perf","--version"],
              ["cat","/proc/sys/kernel/perf_event_paranoid"],["uptime"],
              [build/"benchmarks/lab05_bench","clock"]]
    with (out/"environment.txt").open("w") as stream:
        print("UTC start",datetime.now(timezone.utc).isoformat(),file=stream)
        print(json.dumps(topo,indent=2),file=stream)
        for argv in commands:
            code,text,error=invoke(argv)
            print("\n$",shlex.join(list(map(str,argv))),f"(exit {code})",text+error,file=stream)
        for cpu in topo["allowed"]:
            path=Path(f"/sys/devices/system/cpu/cpu{cpu}/cpufreq")
            for name in ("scaling_governor","scaling_driver","scaling_cur_freq"):
                q=path/name
                if q.exists(): print(f"{q} {q.read_text().strip()}",file=stream)
        print("GLIBC_TUNABLES",os.getenv("GLIBC_TUNABLES",""),file=stream)
        print("LD_PRELOAD",os.getenv("LD_PRELOAD",""),file=stream)
    shutil.copy2(build/"compile_commands.json",out/"compile_commands.json")
    inputs=sorted(LAB.rglob("*.hpp"))
    (out/"source_sha256.txt").write_text("".join(
        f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(ROOT)}\n" for p in inputs))


def pilot(out, build, cases, smoke=False):
    chosen={}
    for case in cases:
        if case["skip"]:
            continue
        if smoke or case["group"]=="B6":
            key=(case["group"],case["impl"],case["mode"],case["policy"])
        else:
            key=(case["group"],case["mode"])
        chosen.setdefault(key,case)
    results=[]
    for case in chosen.values():
        unit=case["batch"] if case["mode"] in ("transfer","burst") else max(case["p"],case["c"])
        limit=1024 if smoke else 8192
        items=min(case["items"],max(unit,limit//unit*unit))
        results.append(record(out,build,case,"pilot",0,items=items))
        if case["trace"]:
            results.append(record(out,build,case,"trace",0,items=items,instrument=True))
    return all(results)


def formal(args, out, build, cases, primary, topo, supported):
    randomizer=random.Random(CLOCK_SEED)
    selected=[c for c in cases if c["group"] in args.groups.split(",")]
    good=[]
    for case in selected:
        if case["skip"]:
            failure(out,case["case"],"warmup",0,"",case["skip"])
        elif record(out,build,case,"warmup",0):
            good.append(case)
    for repeat in range(1,args.repeats+1):
        order=good.copy(); randomizer.shuffle(order)
        print(f"throughput round {repeat}/{args.repeats}, {len(order)} cases",flush=True)
        unsuccessful=[]
        for case in order:
            if not record(out,build,case,"throughput",repeat): unsuccessful.append(case)
        for case in unsuccessful:
            good.remove(case)
            for skipped in range(repeat+1,args.repeats+1):
                failure(out,case["case"],"throughput",skipped,"","skipped after failed repetition")
    latency=[c for c in good if c["latency"]]
    traces=[c for c in good if c["trace"]]
    account=[c for c in good if c["group"]=="B1" and c["impl"] in HP]
    for repeat in range(1,args.repeats+1):
        order=latency+traces
        randomizer.shuffle(order)
        print(f"latency and trace round {repeat}/{args.repeats}, {len(order)} cases",flush=True)
        for case in order:
            if case["trace"]:
                if case in traces and not record(out,build,case,"trace",repeat,instrument=True):
                    traces.remove(case)
            elif case in latency:
                # Independent latency pass; use at least 100k samples pooled over 5 rounds.
                n=min(case["items"],32768)
                record(out,build,case,"latency",repeat,items=n)
    for case in account:
        record(out,build,case,"account",1,instrument=True)
    events=[(c,g) for c in good for g in c["perf"].split(";") if g]
    for case,group in events:
        if group not in supported:
            failure(out,case["case"],f"perf:{group}",0,"","event group probe unavailable")
    for repeat in range(1,args.repeats+1):
        order=events.copy(); randomizer.shuffle(order)
        print(f"perf round {repeat}/{args.repeats}, {len(order)} groups",flush=True)
        for case,group in order:
            if group in supported:
                perf_run(out,build,case,repeat,group)
    if "B5" in args.groups.split(","):
        c2c(out,build,good)
    if "B7" in args.groups.split(","):
        cas_probe(out,build,good,args.repeats)
    return len(good)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode",choices=("smoke","pilot","formal","cas","summarize","pack"))
    parser.add_argument("--output",type=Path,default=ROOT/"build/lab05-benchmark/results")
    parser.add_argument("--build",type=Path,default=ROOT/"build/lab05-benchmark/release")
    parser.add_argument("--groups",default="B1,B2,B3,B4,B5,B6,B7")
    parser.add_argument("--repeats",type=int,default=5)
    args=parser.parse_args()
    out,build=args.output.resolve(),args.build.resolve()
    if args.mode in ("summarize","pack"):
        from summarize import summarize,pack
        (summarize if args.mode=="summarize" else pack)(out)
        return
    if args.mode=="cas":
        with (out/"cases.csv").open(newline="") as stream:
            cases=list(csv.DictReader(stream))
        for c in cases:
            for key in ("items","p","c","capacity","batch","payload"):
                c[key]=int(c[key])
        cas_probe(out,build,cases,args.repeats)
        return
    if args.repeats<5 or not set(args.groups.split(","))<={f"B{i}" for i in range(1,8)}:
        parser.error("formal repeats must be >=5 and group names must be B1–B7")
    if out.exists() and any(out.iterdir()):
        parser.error("output directory must be empty")
    out.mkdir(parents=True,exist_ok=True)
    for argv in (["cmake","-S",LAB,"-B",build,"-G","Ninja","-DCMAKE_BUILD_TYPE=Release",
                  "-DLAB05_BUILD_BENCHMARKS=ON","-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"],
                 ["cmake","--build",build,"--parallel","3"]):
        code,text,error=invoke(argv,240)
        log_command(out,argv,code,text+error)
        if code:
            raise SystemExit(code)
    primary,smt,p_set,topo=topology()
    environment(out,build,topo)
    cases=matrix(primary,smt)
    for case in cases:
        csv_row(out/"cases.csv",case)
    selected=[c for c in cases if c["group"] in args.groups.split(",")]
    manifest=dict(mode=args.mode,groups=args.groups.split(","),repeats=args.repeats,seed=CLOCK_SEED,
                  timeout_s=TIMEOUT,eligible_cases=len(selected),topology=topo,
                  state="running",started=datetime.now(timezone.utc).isoformat(),
                  omissions=["Capacity 1, extreme counter rollover, throwing payloads: known defects outside all experimental inputs.",
                             "Plain Treiber and Michael–Scott run concurrent push only with quiescent drain; other modes are single-thread.",
                             "Padded-only SPSC is a generated experimental control; cached SPSC is production.",
                             "Perf measures the command lifetime; software user filter excludes kernel scheduler events."])
    (out/"manifest.json").write_text(json.dumps(manifest,indent=2)+"\n")
    before=time.monotonic()
    supported=probe_perf(out,primary)
    if args.mode in ("smoke","pilot"):
        ok=pilot(out,build,selected,args.mode=="smoke")
        manifest["state"]="completed" if ok else "pilot_failed"
    else:
        manifest["completed_cases"]=formal(args,out,build,cases,primary,topo,supported)
        manifest["state"]="completed"
    manifest["elapsed_s"]=time.monotonic()-before
    manifest["perf_probe_groups"]=list(supported)
    (out/"manifest.json").write_text(json.dumps(manifest,indent=2)+"\n")
    if args.mode in ("smoke","pilot") and not ok:
        raise SystemExit(1)


if __name__=="__main__":
    main()
