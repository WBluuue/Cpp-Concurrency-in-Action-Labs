#!/usr/bin/env python3
"""Run the counter experiment matrix sequentially, with checked raw records."""
import argparse
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import random
import subprocess
import time
from datetime import datetime, timezone

LAB = Path(__file__).resolve().parents[1]
REPO = LAB.parent
COUNTERS = tuple(f'C{i}' for i in range(1, 7))
THRESHOLDS = (1, 2, 8, 64, 256, 1024, 4096)
SEED = 20261221
REPEATS = 5
ACCURACY_REPEATS = 24
UPDATES = 1_048_699
FREQUENCIES = {'low': 1_000_000, 'medium': 100_000, 'high': 10_000, 'continuous': 0}


def command(*args, **kwargs):
    return subprocess.run(args, text=True, capture_output=True, **kwargs)


def cpu_range(s):
    result = set()
    for part in s.strip().split(','):
        lo, _, hi = part.partition('-')
        result.update(range(int(lo), int(hi or lo) + 1))
    return result


def topology():
    allowed = os.sched_getaffinity(0)
    core_cpus = cpu_range(Path('/sys/bus/event_source/devices/cpu_core/cpus').read_text())
    groups = {}
    for line in command('lscpu', '-b', '-p=CPU,CORE,SOCKET', check=True).stdout.splitlines():
        if line.startswith('#'):
            continue
        cpu, core, socket = map(int, line.split(','))
        if cpu in allowed:
            groups.setdefault((socket, core), []).append(cpu)
    p = [sorted(group) for group in groups.values() if set(group) <= core_cpus]
    e = [sorted(group) for group in groups.values() if not set(group) & core_cpus]
    physical = [group[0] for group in p + e]
    logical = physical + [cpu for group in p + e for cpu in group[1:]]
    if len(p) != 8 or len(physical) != 24 or len(logical) != 32 or len(p[0]) < 2:
        raise ValueError('Current matrix requires the verified 8P+16E / 32 logical CPU topology')
    layouts = {f'scale{n}': logical[:n] for n in (1, 2, 4, 8, 16, 24, 32)}
    layouts.update(single=[p[0][0]]*2, smt=p[0][:2], oversubscribed=logical[:4]*2)
    return layouts, p, e


def matrix(layouts):
    cases = []
    def add(counter, layout, threshold=64, experiments='B1', frequency='none', read_kind='-', reader=-1):
        cases.append(dict(case_id=f'M{len(cases)+1:03}', counter=counter, layout=layout,
                          threads=len(layouts[layout]), cpus=','.join(map(str, layouts[layout])),
                          threshold=threshold, experiments=experiments, frequency=frequency,
                          read_kind=read_kind, reader_cpu=reader, updates_per_thread=UPDATES))
    for n in (1, 2, 4, 8, 16, 24, 32):
        for counter in COUNTERS:
            tags = ['B1', 'B5']
            if n == 2: tags.append('B2')
            if n in (1, 2, 8, 24, 32) and counter in ('C5', 'C6'): tags.append('B3')
            if n in (2, 4): tags.append('B6')
            add(counter, f'scale{n}', experiments=';'.join(tags))
    for layout in ('single', 'smt', 'oversubscribed'):
        for counter in COUNTERS:
            add(counter, layout, experiments='B2;B5')
    for n in (1, 2, 8, 24, 32):
        for threshold in THRESHOLDS:
            if threshold == 64: continue
            for counter in ('C5', 'C6'):
                add(counter, f'scale{n}', threshold, 'B3;B5')
    for n in (2, 4):
        for counter in COUNTERS:
            for kind in ('get', 'exact'):
                for freq in FREQUENCIES:
                    add(counter, f'scale{n}', experiments='B6', frequency=freq, read_kind=kind,
                        reader=layouts['scale8'][n])
    return cases


def args_for(bench, case, updates=None):
    return [str(bench), 'update' if case['frequency']=='none' else 'read', case['counter'],
            str(case['threshold']), str(updates if updates is not None else case['updates_per_thread']),
            case['read_kind'], str(FREQUENCIES.get(case['frequency'], 0)),
            '-' if case['reader_cpu']==-1 else str(case['reader_cpu']), *case['cpus'].split(',')]


def add_row(path, row):
    exists = path.exists()
    with path.open('a', newline='') as stream:
        writer = csv.DictWriter(stream, row.keys(), lineterminator='\n')
        if not exists: writer.writeheader()
        writer.writerow(row)


def measurement(case, result, repeat, updates=None):
    count = updates if updates is not None else case['updates_per_thread']
    row = dict(case, updates_per_thread=count, repeat=repeat, status='ok', exit_code=result.returncode,
               elapsed_s='', total_updates='', exact='', approximate='', throughput_mops='', ns_per_op='',
               global_commits='', commits_per_update='', read_count='', read_hz='', read_mean_ns='', read_p95_ns='')
    if result.returncode:
        row['status'] = 'timeout' if result.returncode == 124 else 'failed'
        return row
    seconds,total,exact,approximate,reads,readmean,p95 = next(csv.reader([result.stdout.strip()]))
    seconds=float(seconds);total=int(total);exact=int(exact);approximate=int(approximate);reads=int(reads)
    threshold = case['threshold'] if case['counter'] in ('C5','C6') else 1
    expected=count*case['threads']; published=(count//threshold)*threshold*case['threads']
    if not (seconds>0 and math.isfinite(seconds) and total==exact==expected and approximate==published):
        raise ValueError('invalid benchmark counts/timing')
    commits = count//threshold*case['threads'] if case['counter'] in ('C5','C6') else ''
    row.update(elapsed_s=seconds,total_updates=total,exact=exact,approximate=approximate,
               throughput_mops=total/seconds/1e6,ns_per_op=seconds*1e9/total,
               global_commits=commits,commits_per_update=commits/total if commits!='' else '',
               read_count=reads,read_hz=reads/seconds,read_mean_ns=readmean,read_p95_ns=p95)
    return row


def run_performance(directory, bench, layouts):
    cases=matrix(layouts)
    (directory/'matrix.json').write_text(json.dumps(cases,indent=2)+'\n')
    print(f'{len(cases)} performance cases, {REPEATS} formal repetitions',flush=True)
    failed=set()
    for repeat in range(REPEATS+1):
        order=cases.copy()
        random.Random(SEED+repeat).shuffle(order)
        print(f'Performance round {repeat} (0 = warmup)',flush=True)
        for case in order:
            if case['counter'] in failed: continue
            result=command('timeout','90s',*args_for(bench,case))
            row=measurement(case,result,repeat)
            add_row(directory/('warmups.csv' if repeat==0 else 'raw.csv'),row)
            if row['status']!='ok':
                with (directory/'errors.log').open('a') as stream:
                    stream.write(f'{case} repeat={repeat}\n{result.stdout}\n{result.stderr}\n')
                failed.add(case['counter'])
                print(f"Blocked {case['counter']}: {case['case_id']} {row['status']}",flush=True)
    return cases,failed


def random_quotas(rng,n,scale,distribution,threshold):
    if distribution=='balanced' or n==1:
        quotas=[rng.randint(4*scale//5,6*scale//5) for _ in range(n)]
    else:
        quotas=[rng.randint(scale//20,scale//4) for _ in range(n)]
        hot=rng.randrange(n)
        quotas[hot]=scale*n-sum(quotas)+quotas[hot]+rng.randint(0,scale//5)
    if threshold>1 and all(q%threshold==0 for q in quotas): quotas[0]+=1
    return quotas


def run_accuracy(directory,bench,layouts,failed):
    rng=random.Random(SEED)
    cases=[(n,t,s,d) for n in (1,4,16) for t in THRESHOLDS for s in (512,8192)
           for d in ('balanced','skewed')]
    cases.append((4,64,0,'zero'))
    print(f'Accuracy: {len(cases)} workload groups, paired C5/C6',flush=True)
    for index,(n,t,scale,distribution) in enumerate(cases,1):
        workloads=([[0]*n] if not scale else
                   [random_quotas(rng,n,scale,distribution,t) for _ in range(ACCURACY_REPEATS)])
        payload=''.join(' '.join(map(str,quota))+'\n' for quota in workloads)
        for name in ('C5','C6'):
            if name in failed: continue
            args=[str(bench),'accuracy',name,str(t),'0','-','0','-',*map(str,layouts[f'scale{n}'])]
            result=command('timeout','90s',*args,input=payload)
            if result.returncode:
                with (directory/'errors.log').open('a') as stream:
                    stream.write(f'Accuracy {index} {name}: {result.returncode}\n{result.stdout}\n{result.stderr}\n')
                failed.add(name)
                continue
            values=list(csv.reader(result.stdout.splitlines()))
            if len(values)!=len(workloads): raise ValueError('missing accuracy trials')
            for repeat,(quota,value) in enumerate(zip(workloads,values),1):
                approx,exact=map(int,value);total=sum(quota)
                residual=sum(q%t for q in quota);bound=n*(t-1)
                assert exact==total and approx==sum(q//t*t for q in quota) and exact-approx==residual<=bound
                add_row(directory/'accuracy_raw.csv',dict(case_id=f'A{index:03}',counter=name,threads=n,
                    cpus=','.join(map(str,layouts[f'scale{n}'])),threshold=t,scale=scale,distribution=distribution,
                    repeat=repeat,seed=SEED,updates_per_shard=';'.join(map(str,quota)),expected=total,
                    exact=exact,approximate=approx,absolute_error=residual,relative_error=residual/exact if exact else '',bound=bound))
        if index%14==0:print(f'Accuracy groups {index}/{len(cases)}',flush=True)


def run_perf(directory,bench,cases,failed):
    events='task-clock:u,context-switches:u,cpu-migrations:u,{cpu_core/cycles/u,cpu_core/instructions/u},{cpu_core/cache-references/u,cpu_core/cache-misses/u}'
    targets=[c for c in cases if c['layout']=='scale2' and c['threshold']==64 and c['frequency']=='none'
             and c['counter'] in ('C3','C4','C5','C6') and c['counter'] not in failed]
    print('Perf: four two-P-core configurations (user-space counters)',flush=True)
    for case in targets:
        for repeat in range(REPEATS+1):
            result=command('timeout','90s','taskset','-c',case['cpus'],'perf','stat','-x',';','--no-big-num',
                           '-e',events,'--',*args_for(bench,case))
            (directory/f"perf_{case['case_id']}_{repeat}.txt").write_text(result.stdout+result.stderr)
            row=measurement(case,result,repeat)
            names={'task-clock:u':'task_clock_ms','context-switches:u':'context_switches_user',
                   'cpu-migrations:u':'cpu_migrations_user','cpu_core/cycles/u':'cycles',
                   'cpu_core/instructions/u':'instructions','cpu_core/cache-references/u':'cache_references',
                   'cpu_core/cache-misses/u':'cache_misses'}
            row.update({v:'' for v in names.values()});row.update({v+'_running_pct':'' for v in names.values()})
            row.update(context_switches='',cpu_migrations='')
            for line in result.stderr.splitlines():
                parts=line.split(';')
                if len(parts)>=5 and parts[2] in names:
                    field=names[parts[2]]
                    try: row[field]=float(parts[0]);row[field+'_running_pct']=float(parts[4])
                    except ValueError: pass
            add_row(directory/'perf_raw.csv',row)


def record_layout(directory, build):
    """Ask GCC for the actual private slot sizes without altering access control."""
    source=build/'layout_probe.cpp'
    dump=build/'layout_probe.classes'
    source.write_text(
        '#include "counters.hpp"\n'
        'static_assert(sizeof(shared_counter<4>) > 0);\n'
        'static_assert(sizeof(padded_shared_counter<4>) > 0);\n'
        'static_assert(sizeof(approximate_counter<4>) > 0);\n'
        'static_assert(sizeof(padded_approximate_counter<4>) > 0);\n'
    )
    args=['g++','-std=c++20','-I',str(LAB),f'-fdump-lang-class={dump}',
          '-c',str(source),'-o',str(build/'layout_probe.o')]
    result=command(*args)
    lines=['Command: '+' '.join(args), 'Exit: '+str(result.returncode),result.stderr]
    if result.returncode==0:
        for block in dump.read_text().split('\n\n'):
            if block.startswith(('Class shared_counter<4>', 'Class padded_shared_counter<4>',
                                 'Class approximate_counter<4>', 'Class padded_approximate_counter<4>')):
                lines.append(block)
    (directory/'layout.txt').write_text('\n'.join(lines)+'\n')


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output',type=Path,default=LAB/'data')
    parser.add_argument('--build',type=Path,default=REPO/'build/lab04-benchmark/release')
    options=parser.parse_args();directory=options.output.resolve();build=options.build.resolve()
    directory.mkdir(parents=True,exist_ok=True)
    if list(directory.iterdir()):raise ValueError('output directory must be empty; preserve existing measurements')
    os.environ['LC_ALL']='C'
    start=time.monotonic()
    layouts,p,e=topology()
    subprocess.run(['cmake','-S',str(LAB),'-B',str(build),'-G','Ninja','-DCMAKE_BUILD_TYPE=Release'],check=True)
    subprocess.run(['cmake','--build',str(build),'--parallel','2'],check=True)
    correctness=command('timeout','120s','ctest','--test-dir',str(build),'--output-on-failure','-V')
    (directory/'correctness.log').write_text(correctness.stdout+correctness.stderr)
    correctness.check_returncode()
    bench=build/'counter_bench'
    environment=f'started={datetime.now(timezone.utc).isoformat()}\nseed={SEED}\nrepeats={REPEATS}\nupdates_per_thread={UPDATES}\naccuracy_repeats={ACCURACY_REPEATS}\nread_intervals_ns={FREQUENCIES}\nlayouts={layouts}\nP_core_groups={p}\nE_core_groups={e}\n'
    environment+=f'counter_sha256={hashlib.sha256((LAB/"counters.hpp").read_bytes()).hexdigest()}\n'
    for args in [('uname','-srm'),('cat','/etc/os-release'),('lscpu',),('lscpu','-e=CPU,CORE,SOCKET,NODE,ONLINE'),('g++','--version'),('ldd','--version'),('perf','--version'),('cat','/proc/sys/kernel/perf_event_paranoid')]:
        result=command(*args);environment+='\n'+' '.join(args)+'\n'+result.stdout+result.stderr
    for cpu in sorted(os.sched_getaffinity(0)):
        base=Path(f'/sys/devices/system/cpu/cpu{cpu}')
        files=[base/'cpufreq/scaling_governor',base/'cache/index0/coherency_line_size']
        environment+=f'cpu{cpu} governor/line_size='+','.join(f.read_text().strip() if f.is_file() else 'unavailable' for f in files)+'\n'
    environment+='\nActual compiler commands:\n'+command('ninja','-C',str(build),'-t','commands','counter_bench').stdout
    (directory/'environment.txt').write_text(environment)
    # Pre-experiment: all counters and read modes; include the expensive 32-thread case.
    cases=matrix(layouts)
    for case in [c for c in cases if (c['layout']=='scale1' and c['frequency']=='none' and c['threshold']==64)
                 or (c['counter']=='C1' and c['layout']=='scale32')
                 or (c['counter']=='C6' and c['layout']=='scale4' and c['frequency'] in ('low','continuous'))]:
        result=command('timeout','90s',*args_for(bench,case,262267))
        add_row(directory/'pilot.csv',measurement(case,result,0,262267))
        result.check_returncode()
    cases,failed=run_performance(directory,bench,layouts)
    run_accuracy(directory,bench,layouts,failed)
    kernel=command('timeout','10s','perf','stat','--all-kernel','-e','context-switches,cpu-migrations','--','true')
    (directory/'perf_kernel_probe.txt').write_text(kernel.stdout+kernel.stderr+f'\nexit={kernel.returncode}\n')
    run_perf(directory,bench,cases,failed)
    record_layout(directory,build)
    (directory/'run_status.json').write_text(json.dumps(dict(elapsed_s=time.monotonic()-start,failed_counters=sorted(failed)),indent=2)+'\n')
    return int(bool(failed))

if __name__=='__main__':
    raise SystemExit(main())
