"""Plot representative slices. CSV files preserve the full matrix."""
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

COLORS=plt.get_cmap("tab20").colors


def plot(out, throughput, latency, perf, reclamation, paths, series, points, cas):
    folder=out/"figures"; folder.mkdir(exist_ok=True)
    plt.rcParams.update({"font.family":"DejaVu Sans","font.size":9,"svg.fonttype":"none","svg.hashsalt":"lab05",
                         "axes.spines.top":False,"axes.spines.right":False})
    l={(x["case"],x["operation"],x["kind"]):x for x in latency}
    pm={(x["case"],x["metric"]):x["median"] for x in perf}
    items={x["case"]:x for x in throughput}
    all_impl=sorted({x["impl"] for x in throughput})
    color={impl:COLORS[i] for i,impl in enumerate(all_impl)}
    spsc=("basic_spsc","padded_spsc","cached_spsc")

    def save(fig,name):
        path=folder/f"{name}.svg"
        fig.savefig(path,bbox_inches="tight",metadata={"Date":None})
        plt.close(fig)
        svg=path.read_text(encoding="utf-8")
        path.write_text("\n".join(line.rstrip() for line in svg.splitlines())+"\n",encoding="utf-8")

    def setup(title,n=1,wide=5):
        fig,aa=plt.subplots(1,n,figsize=(wide*n,3.5),layout="constrained",squeeze=False)
        fig.suptitle(title,fontsize=12)
        for ax in aa[0]: ax.grid(axis="y",alpha=.22); ax.set_axisbelow(True)
        return fig,aa[0]

    def lines(ax,selected,x,y,by=lambda row:row["impl"]):
        names=list(dict.fromkeys(by(r) for r in selected))
        for i,name in enumerate(names):
            data=sorted((r for r in selected if by(r)==name and y(r) not in (None,"")),key=x)
            if data:
                ax.plot([x(r) for r in data],[y(r) for r in data],marker="o",ms=3.2,
                        color=color.get(name,COLORS[i%len(COLORS)]),label=name)
        if ax.get_legend_handles_labels()[0]: ax.legend(fontsize=7,frameon=False)

    def qos(row,op,kind="r"):
        v=l.get((row["case"],op,kind),{}).get("p999_ns","")
        return v/1000 if v!="" else None

    b1=[x for x in throughput if x["group"]=="B1" and x["payload"]=="8" and int(x["p"])+int(x["c"])==1]
    if b1:
        fig,axes=setup("B1 • Single-worker pure operations, 8 B payload",2)
        for ax,mode in zip(axes,("push","pop")):
            data=[x for x in b1 if x["mode"]==mode]
            ax.barh([x["impl"] for x in data],[x["median_ops_s"]/1e6 for x in data],
                    color=[color[x["impl"]] for x in data])
            ax.set_title(mode.capitalize()); ax.set_xlabel("Million successful operations/s")
        save(fig,"b1_throughput")
        fig,axes=setup("B1 • Successful API call latency (separate runs)",2,6)
        for ax,mode,op in zip(axes,("push","pop"),("p","c")):
            data=[x for x in b1 if (x["case"],op,"s") in l and x["mode"]==mode]
            for i,(field,label) in enumerate((("p50_ns","P50"),("p95_ns","P95"),("p99_ns","P99"),
                                              ("p999_ns","P99.9"),("max_ns","Max"))):
                ax.scatter([max(1,l[x["case"],op,"s"][field]) for x in data],range(len(data)),
                           s=16,color=COLORS[2*i],label=label)
            ax.set_yticks(range(len(data)),[x["impl"] for x in data])
            ax.set_xscale("log"); ax.set_xlabel("Nanoseconds (log scale)"); ax.set_title(mode)
            ax.legend(frameon=False,fontsize=7)
        save(fig,"b1_latency")

    b2=[x for x in throughput if x["group"]=="B2"]
    if b2:
        fig,axes=setup("B2 • Alternating push/pop",1,8)
        lines(axes[0],b2,lambda x:int(x["p"]),lambda x:x["median_ops_s"]/1e6)
        axes[0].set(xticks=[1,2,4],xlabel="Mixed workers",ylabel="Million successful operations/s")
        save(fig,"b2_interleaved")

    b3=[x for x in throughput if x["group"]=="B3" and x["impl"] in ("retired_stack","hazard_queue","mutex_ring","mpmc_ring","cached_spsc")]
    models=("1P1C","1P2C","1P4C","2P1C","4P1C","2P2C","4P4C","8P8C")
    def model(x): return f"{x['p']}P{x['c']}C"
    if b3:
        fig,axes=setup("B3 • Bounded churn on distinct physical cores",3,4.7)
        for ax,metric,label in zip(axes,(lambda x:x["median_items_s"]/1e6,
                                         lambda x:x["median_attempts_per_op"],
                                         lambda x:qos(x,"c")),
                                   ("Million transferred items/s","API attempts per success","Pop incl. retries P99.9 (µs)")):
            lines(ax,b3,lambda x:models.index(model(x)),metric)
            ax.set_xticks(range(len(models)),models,rotation=35); ax.set_ylabel(label)
        save(fig,"b3_churn")
        fig,axes=setup("B3 • Fraction of calls that transfer an item",1,7)
        lines(axes[0],b3,lambda x:models.index(model(x)),lambda x:x["success_percent"])
        axes[0].set_xticks(range(len(models)),models); axes[0].set_ylabel("Successful API calls (%)")
        save(fig,"b3_success_rate")

    b4=[x for x in throughput if x["group"]=="B4" and x["impl"] in ("retired_stack","hazard_queue","cached_spsc","mpmc_ring")]
    if b4:
        fig,axes=setup("B4 • Batch size and staged producer/consumer bursts",2,6)
        for ax,field,label in zip(axes,(lambda x:x["median_items_s"]/1e6,lambda x:qos(x,"c")),
                                  ("Million transferred items/s","Pop incl. retries P99.9 (µs)")):
            lines(ax,b4,lambda x:int(x["batch"]),field,lambda x:f"{x['impl']} {x['mode']}")
            ax.set_xscale("log",base=2); ax.set_xticks([1,8,64,256,1024],["1","8","64","256","1024"])
            ax.set_xlabel("Batch size"); ax.set_ylabel(label)
        save(fig,"b4_batch")

    b5=[x for x in throughput if x["group"]=="B5" and x["mode"]=="transfer"]
    def mib(x): return x["median_working_set_bytes"]/2**20
    if b5:
        fig,axes=setup("B5 • SPSC layout and actual ring working set",3,4.4)
        for payload,ax in zip(("8","64","256"),axes):
            data=[x for x in b5 if x["payload"]==payload]
            lines(ax,data,mib,lambda x:x["median_items_s"]/1e6)
            ax.set_xscale("log",base=2); ax.set_title(payload+" B payload")
            ax.set(xlabel="Slot storage (MiB)",ylabel="Million transferred items/s")
        save(fig,"b5_working_set")
        focus=[x for x in b5 if x["payload"]=="64"]
        for name,metrics,labels in (
            ("b5_pmu_misses",("cpu_core/mem_load_retired.l1_miss/u_per_op",
                               "cpu_core/longest_lat_cache.miss/u_per_op",
                               "cpu_core/dtlb_load_misses.walk_completed/u_per_op"),
                             ("Retired L1 load misses/op","LLC misses/op","dTLB load walks/op")),
            ("b5_pmu_cost",("cpu_core/cycles/u_per_op","ipc"),("User cycles / successful op","User IPC"))):
            if not any((x["case"],m) in pm for x in focus for m in metrics): continue
            fig,axes=setup("B5 • P-core PMU, 64 B payload, whole command",len(metrics),4.6)
            for ax,metric,label in zip(axes,metrics,labels):
                lines(ax,focus,mib,lambda x:pm.get((x["case"],metric)))
                ax.set_xscale("log",base=2); ax.set(xlabel="Slot storage (MiB)",ylabel=label)
            save(fig,name)

    if reclamation:
        policies=("every","2H","4H","8H")
        hp=[x for x in reclamation if x["impl"] in ("retired_stack","hazard_queue")]
        path={(x["case"],x["path"]):x for x in paths}
        fig,axes=setup("B6 • Reclamation policy, one pop worker",4,4)
        for ax,metric,label in zip(axes,
                                  (lambda x:items[x["case"]]["median_ops_s"]/1e6,
                                   lambda x:x["peak_pending_bytes"]/1024,
                                   lambda x:path.get((x["case"],"normal"),{}).get("p999_ns"),
                                   lambda x:x["scan_p50_ns"]/1000 if x["scan_p50_ns"]!="" else None),
                                  ("Million pops/s (clean build)","Peak retired storage (KiB)",
                                   "Normal pop P99.9 (ns)","Median scan duration (µs)")):
            usable=[x for x in hp if x["case"] in items]
            lines(ax,usable,lambda x:policies.index(x["policy"]),metric)
            ax.set_xticks(range(4),policies); ax.set_ylabel(label)
        save(fig,"b6_threshold")
        baseline=[x for x in paths if x["policy"]=="2H"]
        fig,axes=setup("B6 • Conditional pop latency under production scan threshold",1,9)
        ax=axes[0]
        for i,(f,label) in enumerate((("p50_ns","P50"),("p99_ns","P99"),("p999_ns","P99.9"),
                                      ("p9999_ns","P99.99"),("max_ns","Max"))):
            ax.scatter([x[f] for x in baseline],range(len(baseline)),s=18,color=COLORS[i],label=label)
        ax.set_yticks(range(len(baseline)),[x["impl"]+" / "+x["path"] for x in baseline])
        ax.set_xscale("log"); ax.set_xlabel("Measured pop latency (ns)"); ax.legend(frameon=False)
        save(fig,"b6_paths")
        baseline_cases=[x for x in hp if x["policy"]=="2H" and x["case"] in series]
        if baseline_cases:
            fig,axes=setup("B6 • First 2,200 operations of repetition 1",2,5.8)
            for case in baseline_cases:
                points_to_draw=series[case["case"]]
                axes[0].plot([v[0] for v in points_to_draw],[v[1] for v in points_to_draw],
                             label=case["impl"],alpha=.8)
                axes[1].plot([v[0] for v in points_to_draw],[v[2] for v in points_to_draw],
                             label=case["impl"],alpha=.7)
            axes[0].set_ylabel("Retired nodes after each pop")
            axes[1].set_yscale("log"); axes[1].set_ylabel("Pop latency (ns)")
            for ax in axes: ax.set_xlabel("Pop index"); ax.legend(frameon=False)
            save(fig,"b6_trace")
        if points:
            fig,axes=setup("B6 • Scan duration versus nodes reclaimed",1,7)
            for case in hp:
                v=points.get(case["case"],[])
                if v:
                    axes[0].scatter([x for x,y in v],[y/1000 for x,y in v],s=5,alpha=.25,
                                    label=f"{case['impl']} {case['policy']}")
            axes[0].set(xlabel="Reclaimed nodes in a scan",ylabel="Scan duration (µs)")
            axes[0].set_yscale("log"); axes[0].legend(frameon=False,fontsize=7)
            save(fig,"b6_scan_cost")
        fig,axes=setup("B6 • Tail latency by reclamation policy",2,5)
        for ax,kind in zip(axes,("normal","scan")):
            lines(ax,hp,lambda x:policies.index(x["policy"]),
                  lambda x:path[(x["case"],kind)]["p999_ns"]/1000 if (x["case"],kind) in path else None)
            ax.set_xticks(range(4),policies); ax.set_title(kind); ax.set_ylabel("Pop P99.9 (µs)")
        save(fig,"b6_tail_by_policy")
        fig,axes=setup("B6 • All pop samples, including scans",2,5)
        for ax,impl in zip(axes,("retired_stack","hazard_queue")):
            data=[x for x in hp if x["impl"]==impl]
            for metric,label in (("pop_p99_ns","P99"),("pop_p999_ns","P99.9"),
                                 ("pop_p9999_ns","P99.99"),("pop_max_ns","Max")):
                ax.plot([policies.index(x["policy"]) for x in data],[x[metric]/1000 for x in data],
                        "o-",label=label)
            ax.set_xticks(range(4),policies); ax.set_title(impl)
            ax.set_yscale("log"); ax.set_ylabel("Pop duration (µs)"); ax.legend(frameon=False)
        save(fig,"b6_overall_tail")

    b7=[x for x in throughput if x["group"]=="B7" and x["tag"].startswith("churn") and x["impl"] in
        ("mutex_stack","hazard_queue","mpmc_ring","cached_spsc")]
    layouts=("single","smt","physical","oversub","unpinned")
    if b7:
        for tag in ("churn 1P1C","churn 2P2C"):
            selected=[x for x in b7 if x["tag"]==tag]
            if not selected: continue
            fig,axes=setup(f"B7 • {tag} by worker affinity",3,4.5)
            for ax,metric,label in zip(axes,(lambda x:x["median_items_s"]/1e6,
                                             lambda x:qos(x,"c"),
                                             lambda x:x["median_context_switches_per_op"]),
                                          ("Million transferred items/s","Pop incl. retries P99.9 (µs)",
                                           "Worker context switches/op")):
                lines(ax,selected,lambda x:layouts.index(x["layout"]),metric)
                ax.set_xticks(range(len(layouts)),layouts,rotation=25); ax.set_ylabel(label)
            save(fig,"b7_affinity_"+tag.split()[-1].lower())
    if cas:
        layouts=("single","smt","physical","oversub","unpinned")
        fig,axes=setup("B7 • MPMC CAS diagnostic (instrumented; separate from throughput)",2,5.2)
        for ax,metric,label in zip(axes,("median_cas_failures_per_op","median_api_failures_per_op"),
                                   ("CAS failures per successful op","Failed API calls per successful op")):
            lines(ax,cas,lambda x:layouts.index(x["layout"]),lambda x:x[metric],lambda x:x["tag"])
            ax.set_xticks(range(len(layouts)),layouts,rotation=20); ax.set_ylabel(label)
        save(fig,"b7_cas_diagnostic")
