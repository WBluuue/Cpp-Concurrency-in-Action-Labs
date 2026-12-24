"""Validate and aggregate raw records. Integer-ns histograms give exact nearest-rank percentiles."""
from collections import Counter, defaultdict
import csv
import gzip
import json
import math
from pathlib import Path
from statistics import mean, median, stdev
from zipfile import ZIP_DEFLATED, ZipFile

from run import BENCH, LAB, ROOT


def rows(path):
    if path.exists():
        with path.open(newline="") as stream:
            yield from csv.DictReader(stream)


def write(path, entries):
    entries=list(entries)
    if not entries:
        return
    with path.open("w",newline="") as stream:
        w=csv.DictWriter(stream,entries[0].keys(),lineterminator="\n")
        w.writeheader()
        w.writerows(entries)


def rounded(x):
    return round(x,7)


def distributions(hist):
    count=sum(hist.values())
    fields=("samples","mean_ns","p50_ns","p95_ns","p99_ns","p999_ns","p9999_ns","max_ns")
    if not count:
        return dict(zip(fields,(0,)+("",)*(len(fields)-1)))
    targets=[(count*q+9999)//10000 for q in (5000,9500,9900,9990,9999,10000)]
    quantiles=[]
    current=0
    for value,occurs in sorted(hist.items()):
        current+=occurs
        while len(quantiles)<len(targets) and targets[len(quantiles)]<=current:
            quantiles.append(value)
    return dict(zip(fields,[count,rounded(sum(value*n for value,n in hist.items())/count),*quantiles]))


def throughput(out,cases):
    groups=defaultdict(list)
    seen=set()
    for r in rows(out/"throughput_raw.csv"):
        key=(r["case"],r["repeat"])
        if key in seen: raise ValueError(f"duplicate throughput row {key}")
        seen.add(key)
        if r["status"]!="ok": continue
        ops,push,pop,ns=[int(r[k]) for k in ("ops","pushes","pops","wall_ns")]
        if ops!=push+pop or not math.isclose(float(r["ops_s"]),ops*1e9/ns,rel_tol=1e-9):
            raise ValueError(f"invalid throughput row {key}")
        groups[r["case"]].append(r)
    summary=[]
    for case,trial in sorted(groups.items()):
        record=dict(cases[case],repetitions=len(trial))
        for metric in ("ops_s","items_s","attempts_per_op","wall_ns","cleanup_ns","validation_ns",
                       "context_switches_per_op","push_fail","pop_fail","working_set_bytes"):
            values=[float(x[metric]) for x in trial]
            record[f"median_{metric}"]=rounded(median(values))
        values=[float(x["ops_s"]) for x in trial]
        record.update(min_ops_s=rounded(min(values)),max_ops_s=rounded(max(values)),
                      mean_ops_s=rounded(mean(values)),
                      cv_percent=rounded(100*stdev(values)/mean(values)) if len(values)>1 else "",
                      success_percent=rounded(100/record["median_attempts_per_op"]))
        summary.append(record)
    write(out/"throughput_summary.csv",summary)
    return summary


def latency(out,cases):
    groups=defaultdict(Counter)
    raw=out/"latency_samples.csv.gz"
    if raw.exists():
        with gzip.open(raw,"rt",newline="") as stream:
            r=csv.reader(stream)
            next(r)
            for case,rep,worker,op,kind,val in r:
                groups[case,op,kind][int(val)]+=1
    summary=[dict(cases[case],operation=op,kind=kind,**distributions(hist))
             for (case,op,kind),hist in sorted(groups.items())]
    write(out/"latency_summary.csv",summary)
    return summary


def perf(out,cases):
    by_rep=defaultdict(dict)
    bad=Counter()
    for row in rows(out/"perf_raw.csv"):
        if row["status"]=="ok":
            by_rep[row["case"],row["repeat"],row["group"]][row["event"]]=(float(row["count"]),float(row["per_op"]))
        else:
            bad[row["event"],row["status"]]+=1
    groups=defaultdict(list)
    ratios={
        "core":("ipc","cpu_core/instructions/u","cpu_core/cycles/u"),
        "cache":("llc_miss_percent","cpu_core/longest_lat_cache.miss/u","cpu_core/longest_lat_cache.reference/u"),
        "branches":("branch_miss_percent","cpu_core/branch-misses/u","cpu_core/branches/u"),
    }
    for (case,_,group),values in by_rep.items():
        for event,(_,per_op) in values.items():
            groups[case,event+"_per_op"].append(per_op)
        if group in ratios:
            label,num,denom=ratios[group]
            if num in values and denom in values and values[denom][0]:
                groups[case,label].append(values[num][0]/values[denom][0]*(1 if label=="ipc" else 100))
        if group=="l1":
            hit=values.get("cpu_core/mem_load_retired.l1_hit/u",(0,0))[0]
            miss=values.get("cpu_core/mem_load_retired.l1_miss/u",(0,0))[0]
            if len(values)==2 and hit+miss:
                groups[case,"l1_retired_miss_percent"].append(100*miss/(hit+miss))
    summary=[dict(cases[case],metric=event,valid_runs=len(values),median=rounded(median(values)),
                  minimum=rounded(min(values)),maximum=rounded(max(values)))
             for (case,event),values in sorted(groups.items())]
    write(out/"perf_summary.csv",summary)
    write(out/"perf_unavailable_summary.csv",[dict(event=e,status=s,observations=n) for (e,s),n in sorted(bad.items())])
    return summary,bad


def reclamation(out,cases):
    paths=defaultdict(Counter)
    scans=defaultdict(Counter)
    sums=defaultdict(Counter)
    series=defaultdict(list)
    points=defaultdict(list)
    raw=out/"reclamation_trace.csv.gz"
    if raw.exists():
        with gzip.open(raw,"rt",newline="") as stream:
            r=csv.reader(stream)
            next(r)
            for case,repeat,worker,record,operation,active,latency,scan,before,after,retired,freed,pending in r:
                latency,scan,before,after,pending=map(int,(latency,scan,before,after,pending))
                scan_flag=before>0
                paths[case,"scan" if scan_flag else "normal"][latency]+=1
                s=sums[case]
                s["pending_sum"]+=pending
                s["peak"]=max(s["peak"],pending,before)
                s["ops"]+=1
                if scan_flag:
                    scans[case][scan]+=1
                    s["before_sum"]+=before
                    s["after_sum"]+=after
                    s["freed_sum"]+=before-after
                    s["scans"]+=1
                    if len(points[case])<2048:
                        points[case].append((before-after,scan))
                if repeat=="1" and int(operation)<=2200:
                    series[case].append((int(operation),pending,latency,scan_flag))
    runs=defaultdict(list)
    accounting=[]
    for row in rows(out/"reclamation_runs.csv"):
        if row["status"]=="ok" and row["repeat"]!="0":
            if row["mode"]=="account":
                accounting.append(dict(cases[row["case"]],**{k:v for k,v in row.items() if k!="case"},
                                       pending_at_timed_end=int(row["retired"])-int(row["reclaimed"])))
            else:
                runs[row["case"]].append(row)
    summary=[]
    for case,s in sorted(sums.items()):
        trial=runs[case]
        if not trial: continue
        c=cases[case]
        def med(k): return rounded(median(int(x[k]) for x in trial))
        count=s["scans"]
        size=int(trial[0]["node_bytes"])
        hp=c["impl"] in ("retired_stack","hazard_queue")
        overall=paths[case,"normal"]+paths[case,"scan"]
        scan_time=sum(duration*n for duration,n in scans[case].items())
        summary.append(dict(c,trace_runs=len(trial),items_per_run=c["items"],
                            allocated_nodes_per_run=int(c["items"])+int(c["impl"].endswith("queue")),
                            retired_nodes_per_run=med("retired"),reclaimed_before_cleanup_per_run=med("reclaimed") if hp else int(c["items"]),
                            pending_after_worker_exit=med("retired")-med("reclaimed"),
                            cleaned_at_destructor=med("cleaned"),peak_active_nodes=int(c["items"]),
                            node_bytes=size,fixed_object_bytes=med("object_bytes"),
                            fixed_retired_list_bytes=int(trial[0]["object_bytes"])-(8 if c["impl"]=="retired_stack" else 16) if hp else 0,
                            mean_pending_nodes=rounded(s["pending_sum"]/s["ops"]),
                            peak_pending_nodes=s["peak"],peak_pending_bytes=s["peak"]*size,
                            mean_pending_bytes=rounded(s["pending_sum"]*size/s["ops"]),scan_count=count,
                            scans_per_pop=rounded(count/s["ops"]),
                            mean_scan_pre_nodes=rounded(s["before_sum"]/count) if count else "",
                            mean_scan_post_nodes=rounded(s["after_sum"]/count) if count else "",
                            mean_nodes_reclaimed_per_scan=rounded(s["freed_sum"]/count) if count else "",
                            scan_ns_per_reclaimed_node=rounded(scan_time/s["freed_sum"]) if s["freed_sum"] else "",
                            scan_ns_per_pop=rounded(scan_time/s["ops"]),
                            median_cleanup_ns=med("cleanup_ns"),
                            **{k:med(k) for k in ("allocator_free_before","allocator_free_after",
                                                  "allocator_arena_before","allocator_arena_after")},
                            **{"pop_"+k:v for k,v in distributions(overall).items()},
                            **{"scan_"+k:v for k,v in distributions(scans[case]).items()}))
    path_summary=[dict(cases[c],path=p,**distributions(h)) for (c,p),h in sorted(paths.items()) if h]
    write(out/"reclamation_summary.csv",summary)
    write(out/"reclamation_path_summary.csv",path_summary)
    write(out/"pure_operation_retirement.csv",accounting)
    return summary,path_summary,series,points


def summarize(out):
    cases={r["case"]:r for r in rows(out/"cases.csv")}
    if not cases:
        raise ValueError("missing cases.csv")
    t=throughput(out,cases)
    l=latency(out,cases)
    p,bad=perf(out,cases)
    r,paths,series,points=reclamation(out,cases)
    cas_groups=defaultdict(list)
    for value in rows(out/"cas_raw.csv"):
        if value["repeat"]=="0": continue
        if int(value["cas_attempts"])!=int(value["cas_failures"])+int(value["ops"]):
            raise ValueError("invalid CAS accounting")
        cas_groups[value["case"]].append(value)
    cas_summary=[dict(cases[key],repetitions=len(values),
                      median_cas_attempts=median(int(x["cas_attempts"]) for x in values),
                      median_cas_failure_percent=rounded(100*median(int(x["cas_failures"])/int(x["cas_attempts"]) for x in values)),
                      median_cas_failures_per_op=median(float(x["cas_failures_per_op"]) for x in values),
                      median_api_failures_per_op=median(int(x["api_fail"])/int(x["ops"]) for x in values))
                 for key,values in sorted(cas_groups.items())]
    write(out/"cas_summary.csv",cas_summary)
    lat={(x["case"],x["operation"],x["kind"]):x for x in l}
    affinity=[]
    for x in t:
        if x["group"]=="B7":
            affinity.append(dict(x,pop_retry_p999_ns=lat.get((x["case"],"c","r"),{}).get("p999_ns",""),
                                 push_retry_p999_ns=lat.get((x["case"],"p","r"),{}).get("p999_ns","")))
    write(out/"affinity_results.csv",affinity)
    manifest=json.loads((out/"manifest.json").read_text())
    results=dict(registered_cases=len(cases),eligible_cases=manifest["eligible_cases"],
                 throughput_cases=len(t),throughput_success=sum(x["repetitions"] for x in t),
                 invalidated_or_missing_cases=[x["case"] for x in t if x["repetitions"]!=manifest["repeats"]],
                 warmups=sum(x["status"]=="ok" for x in rows(out/"warmups.csv")),
                 latency_samples=sum(x["samples"] for x in l),
                 latency_api_success=sum(x["samples"] for x in l if x["kind"]=="s"),
                 latency_cases=len({x["case"] for x in l}),
                 latency_runs=sum(x["status"]=="ok" for x in rows(out/"latency_runs.csv")),
                 trace_samples=sum(x["samples"] for x in paths),
                 perf_command_runs=len({(x["case"],x["repeat"],x["group"]) for x in rows(out/"perf_raw.csv")}),
                 perf_event_values=sum(x["status"]=="ok" for x in rows(out/"perf_raw.csv")),
                 cas_diagnostic_runs=sum(x["repetitions"] for x in cas_summary),
                 cas_warmups=sum(x["repeat"]=="0" for x in rows(out/"cas_raw.csv")),
                 failures=sum(1 for _ in rows(out/"failures.csv")),
                 groups={g:sum(x["group"]==g for x in t) for g in manifest["groups"]})
    (out/"audit.json").write_text(json.dumps(results,indent=2)+"\n")
    lines=["# Lab05 本轮测量", "", f"正式吞吐量配置 {len(t)} 个，成功重复 {results['throughput_success']} 次。",
           f"延迟原始样本 {results['latency_samples']} 条，回收轨迹 {results['trace_samples']} 条。", "",
           "| 组别 | 成功配置 |", "|---|---:|"]
    lines.extend(f"| {g} | {n} |" for g,n in results["groups"].items())
    lines.extend(["","## 代表性实测中位数","",
                  "| 配置 | 实现 | 工作负载 | 布局 | M ops/s |",
                  "|---|---|---|---|---:|"])
    for group in manifest["groups"]:
        pick=[x for x in t if x["group"]==group][:2]
        lines.extend(f"| {x['case']} | {x['impl']} | {x['mode']} | {x['layout']} | {x['median_ops_s']/1e6:.3f} |" for x in pick)
    lines.extend(["","事件权限、复用比例和失败明细见原始记录。PMU 计数覆盖被测进程生命周期。",
                  "少样本分位数仅描述本轮观测。未使用普通 Cache Miss 归因 False Sharing。"])
    (out/"findings.md").write_text("\n".join(lines)+"\n")
    from plot import plot
    plot(out,t,l,p,r,paths,series,points,cas_summary)
    print(json.dumps(results,indent=2))


def pack(out):
    archive=out.parent/(out.name+"-lab05.zip")
    with ZipFile(archive,"w",compression=ZIP_DEFLATED,compresslevel=5) as z:
        for p in sorted(out.rglob("*")):
            if p.is_file() and not p.name.startswith("."):
                z.write(p,Path("results")/p.relative_to(out))
        for p in sorted(LAB.rglob("*")):
            if p.is_file() and not {"__pycache__","build","results","figures"}.intersection(p.relative_to(LAB).parts):
                z.write(p,p.relative_to(ROOT))
    with ZipFile(archive) as z:
        if z.testzip() is not None:
            raise ValueError("archive integrity check failed")
        print(f"{archive} ({len(z.namelist())} files, {archive.stat().st_size} bytes)")
