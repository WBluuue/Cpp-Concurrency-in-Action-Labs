#!/usr/bin/env python3
"""Audit archived trials, calculate summaries and produce the eight Lab04 figures."""
import argparse
import csv
from collections import defaultdict
from itertools import groupby
import json
import math
from pathlib import Path
from statistics import mean, median, stdev

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
import numpy as np

LAB=Path(__file__).resolve().parents[1]
COLORS=dict(zip(('C1','C2','C3','C4','C5','C6'),('#555c68','#3373ae','#a45a28','#d68b31','#287d75','#69ad9c')))
LABELS=dict(zip(COLORS,('C1 Mutex','C2 Atomic','C3 Sharded','C4 Padded sharded','C5 Approximate','C6 Padded approximate')))
FREQ=('none','low','medium','high','continuous')
THRESHOLD_TICKS=(1,2,8,64,256,1024,4096)


def load(path):
    with path.open(newline='') as f:return list(csv.DictReader(f))


def save(path,rows):
    if not rows:raise ValueError(f'no rows for {path}')
    with path.open('w',newline='') as f:
        w=csv.DictWriter(f,rows[0].keys(),lineterminator='\n');w.writeheader();w.writerows(rows)


def groups(rows,fields):
    result=defaultdict(list)
    for row in rows:result[tuple(row[key] for key in fields)].append(row)
    return result


def stats(values):
    if not values:return dict(mean='',median='',p95='',min='',max='',stdev='',cv_percent='')
    v=sorted(values);avg=mean(v);sd=stdev(v) if len(v)>1 else 0
    return dict(mean=avg,median=median(v),p95=v[math.ceil(.95*len(v))-1],min=v[0],max=v[-1],
                stdev=sd,cv_percent=100*sd/avg if avg else 0)


def audit_and_summarize(data):
    cases=json.loads((data/'matrix.json').read_text())
    registered={c['case_id']:c for c in cases}
    raw=load(data/'raw.csv');warmups=load(data/'warmups.csv')
    assert len(registered)==len(cases)
    for collection,expected in ((raw,set(range(1,6))),(warmups,{0})):
        by_case=groups(collection,('case_id',))
        for case in cases:
            samples=by_case[(case['case_id'],)]
            assert {int(r['repeat']) for r in samples}==expected and len(samples)==len(expected),case
            for row in samples:
                assert all(row[name]==str(value) for name,value in registered[row['case_id']].items())
                if row['status']!='ok':continue
                n=int(row['threads']);t=int(row['threshold']) if row['counter'] in ('C5','C6') else 1
                quota=int(row['updates_per_thread']);total=n*quota;sec=float(row['elapsed_s'])
                assert int(row['total_updates'])==int(row['exact'])==total
                assert int(row['approximate'])==n*(quota//t)*t
                assert math.isclose(float(row['throughput_mops']),total/sec/1e6,rel_tol=1e-12)
                assert math.isclose(float(row['ns_per_op']),sec*1e9/total,rel_tol=1e-12)
                assert math.isclose(float(row['read_hz']),int(row['read_count'])/sec,rel_tol=1e-12)
    result=[]
    metric_names=('elapsed_s','throughput_mops','ns_per_op','read_count','read_hz','read_mean_ns','read_p95_ns')
    for (case_id,),trials in groups(raw,('case_id',)).items():
        valid=[r for r in trials if r['status']=='ok']
        row=dict(registered[case_id],successful_runs=len(valid),failed_runs=len(trials)-len(valid))
        for field in metric_names:
            row.update({field+'_'+key:value for key,value in stats([float(r[field]) for r in valid if r[field]!='']).items()})
        row['theoretical_global_commits']=valid[0]['global_commits'] if valid else ''
        row['commits_per_update']=valid[0]['commits_per_update'] if valid else ''
        result.append(row)
    result.sort(key=lambda r:r['case_id'])
    lookup={(r['counter'],r['layout'],r['threshold'],r['frequency'],r['read_kind']):r for r in result}
    for r in result:
        base=lookup.get((r['counter'],'scale1',r['threshold'],'none','-'))
        if base is None: base=lookup[(r['counter'],'scale1',64,'none','-')]
        rate=r['throughput_mops_median'];reference=base['throughput_mops_median']
        r['speedup']=rate/reference if rate!='' and reference else ''
        r['parallel_efficiency']=r['speedup']/r['threads'] if r['speedup']!='' else ''
        idle=lookup.get((r['counter'],r['layout'],r['threshold'],'none','-'))
        r['update_throughput_ratio']=rate/idle['throughput_mops_median'] if idle and rate!='' and idle['throughput_mops_median'] else ''
        r['update_throughput_loss_percent']=100*(1-r['update_throughput_ratio']) if r['update_throughput_ratio']!='' else ''
    save(data/'summary.csv',result)
    padding=[]
    for r in result:
        if r['counter'] not in ('C3','C5') or r['frequency']!='none':continue
        partner='C4' if r['counter']=='C3' else 'C6'
        padded=lookup[(partner,r['layout'],r['threshold'],'none','-')]
        plain_rate,padded_rate=r['throughput_mops_median'],padded['throughput_mops_median']
        padding.append(dict(pair=r['counter']+'/'+partner,layout=r['layout'],threads=r['threads'],cpus=r['cpus'],
            threshold=r['threshold'],plain_mops=plain_rate,padded_mops=padded_rate,
            padding_speedup=padded_rate/plain_rate if plain_rate and padded_rate!='' else ''))
    save(data/'padding_summary.csv',padding)
    accuracy=load(data/'accuracy_raw.csv')
    for row in accuracy:
        q=list(map(int,row['updates_per_shard'].split(';')));t=int(row['threshold']);e=sum(q);a=sum(x//t*t for x in q)
        assert len(q)==int(row['threads']) and int(row['expected'])==int(row['exact'])==e
        assert int(row['approximate'])==a and int(row['absolute_error'])==e-a<=len(q)*(t-1)
        assert row['relative_error']=='' if not e else math.isclose(float(row['relative_error']),(e-a)/e)
    for _,pair in groups(accuracy,('case_id','repeat')).items():
        assert len(pair)==2 and pair[0]['updates_per_shard']==pair[1]['updates_per_shard'] and pair[0]['absolute_error']==pair[1]['absolute_error']
    accuracy_summary=[]
    keys=('case_id','counter','threads','threshold','scale','distribution')
    for key,trials in groups(accuracy,keys).items():
        n=1 if key[-1]=='zero' else 24
        assert len(trials)==n and {int(r['repeat']) for r in trials}==set(range(1,n+1))
        row=dict(zip(keys,key),trials=n)
        for field in ('absolute_error','relative_error'):
            row.update({field+'_'+k:v for k,v in stats([float(r[field]) for r in trials if r[field]!='']).items()})
        accuracy_summary.append(row)
    save(data/'accuracy_summary.csv',accuracy_summary)
    perf=load(data/'perf_raw.csv')
    perf_summary=[]
    for (case_id,),trials in groups([r for r in perf if r['repeat']!='0'],('case_id',)).items():
        assert len(trials)==5
        valid=[r for r in trials if r['status']=='ok'];row=dict(registered[case_id],successful_runs=len(valid))
        for field in ('cycles','instructions','cache_references','cache_misses','task_clock_ms','context_switches','cpu_migrations','context_switches_user','cpu_migrations_user'):
            values=[float(r[field]) for r in valid if r[field]!='']
            row[field+'_median']=median(values) if values else ''
            if field in ('cycles','instructions','cache_references','cache_misses'):
                row[field+'_per_update_median']=median([float(r[field])/int(r['total_updates']) for r in valid if r[field]!='']) if values else ''
        ipc=[float(r['instructions'])/float(r['cycles']) for r in valid if r['instructions'] and r['cycles'] and float(r['cycles'])]
        row['ipc_median']=median(ipc) if ipc else ''
        ratios=[float(r[key]) for r in valid for key in r if key.endswith('_running_pct') and r[key]!='']
        row['min_running_percent']=min(ratios) if ratios else ''
        perf_summary.append(row)
    save(data/'perf_summary.csv',perf_summary)
    print(f'Audit: {len(raw)} formal, {len(warmups)} warmups, {len(accuracy)} accuracy records, {len(perf)} perf records')
    return result,padding,accuracy_summary


def select(rows,**filters):
    return [r for r in rows if all(str(r[k])==str(v) for k,v in filters.items())]


def write_figure(fig,folder,name):
    path=folder/(name+'.svg');fig.savefig(path,metadata={'Date':None});plt.close(fig)
    path.write_text('\n'.join(line.rstrip() for line in path.read_text().splitlines())+'\n')


def plot(data,folder):
    rows,padding,accuracy=audit_and_summarize(data)
    folder.mkdir(exist_ok=True)
    plt.rcParams.update({'font.family':'DejaVu Sans','font.size':10,'axes.spines.top':False,'axes.spines.right':False,
        'axes.grid':True,'axes.grid.axis':'y','axes.axisbelow':True,'grid.color':'#dce3eb','legend.frameon':False,
        'lines.linewidth':1.8,'svg.fonttype':'none','svg.hashsalt':'lab04'})
    baseline=[r for r in rows if 'B1' in r['experiments'].split(';')]
    for field,title,ylabel,name in [('throughput_mops_median','Concurrent update throughput','M updates/s','scalability'),
                                   ('speedup','Scalability relative to one worker','Throughput ratio','speedup')]:
        fig,ax=plt.subplots(figsize=(8.6,4.4),layout='constrained')
        for c,color in COLORS.items():
            series=sorted(select(baseline,counter=c),key=lambda r:r['threads']);x=[r['threads'] for r in series]
            ax.plot(x,[r[field] for r in series],marker='o',color=color,label=LABELS[c])
        if field=='speedup':ax.plot(x,x,'--',color='#999999',label='Ideal scaling')
        ax.set(title=title,xlabel='Workers (P-core first, then E-core, then SMT)',
               ylabel=ylabel+' (log scale)',xticks=x)
        ax.set_yscale('log')
        fig.legend(*ax.get_legend_handles_labels(),loc='outside lower center',ncols=3)
        write_figure(fig,folder,name)
    fig,ax=plt.subplots(figsize=(8.8,4.4),layout='constrained');x=np.arange(6)
    for i,(layout,label) in enumerate((('single','One logical CPU'),('smt','SMT siblings'),('scale2','Two P-cores'))):
        rates=[select(rows,counter=c,layout=layout,threshold=64,frequency='none')[0]['throughput_mops_median'] for c in COLORS]
        ax.bar(x+(i-1)*.24,rates,.23,label=label,color=('#a7b4c5','#648bb4','#244d74')[i])
    ax.set(title='Two workers · CPU topology',xticks=x,xticklabels=COLORS.keys(),ylabel='M updates/s');ax.legend()
    write_figure(fig,folder,'cpu_topology')
    fig,axes=plt.subplots(2,3,figsize=(12,6.2),layout='constrained');fig.suptitle('Approximate counters · threshold sweep')
    for ax,n in zip(axes.flat,(1,2,8,24,32)):
        for c in ('C5','C6'):
            series=sorted([r for r in select(rows,counter=c,layout=f'scale{n}',frequency='none') if 'B3' in r['experiments']],key=lambda r:r['threshold'])
            ax.plot([r['threshold'] for r in series],[r['throughput_mops_median'] for r in series],'-o',color=COLORS[c],label=LABELS[c])
        ax.set_xscale('log',base=2)
        ax.set(xticks=THRESHOLD_TICKS,xticklabels=('1','2','8','64','256','1k','4k'),
               title=f'{n} workers',xlabel='Threshold',ylabel='M updates/s')
    axes[1,2].axis('off');axes[0,0].legend();write_figure(fig,folder,'threshold_throughput')
    fig,axes=plt.subplots(2,2,figsize=(10,7),layout='constrained');fig.suptitle('Accuracy · both approximate counters agree for identical workloads')
    for (scale,axrow) in zip((512,8192),axes):
        for ax,(metric,label) in zip(axrow,(('absolute_error','Median absolute error'),('relative_error','Median relative error (%)'))):
            for n,color in zip((1,4,16),('#3373ae','#ae642e','#287d75')):
                for dist,dash in (('balanced','-'),('skewed','--')):
                    s=sorted(select(accuracy,counter='C5',threads=n,scale=scale,distribution=dist),key=lambda r:int(r['threshold']))
                    ax.plot([int(r['threshold']) for r in s],[r[metric+'_median']*(100 if metric=='relative_error' else 1) for r in s],
                            marker='o',linestyle=dash,color=color,label=f'{n} workers · {dist}')
            ax.set_xscale('log',base=2)
            ax.set_yscale('symlog',linthresh=1)
            ax.set(xticks=THRESHOLD_TICKS,xticklabels=THRESHOLD_TICKS,ylim=(0,None),
                   title=f'Scale {scale}',xlabel='Threshold',ylabel=label)
    fig.legend(*axes[0,0].get_legend_handles_labels(),loc='outside lower center',ncols=3,fontsize=9)
    write_figure(fig,folder,'accuracy')
    fig,ax=plt.subplots(figsize=(10,4.5),layout='constrained')
    order=['scale1','single','smt','scale2','scale4','oversubscribed','scale8','scale16','scale24','scale32']
    for pair,color in (('C3/C4',COLORS['C4']),('C5/C6',COLORS['C6'])):
        values=[select(padding,pair=pair,layout=layout,threshold=64)[0]['padding_speedup'] for layout in order]
        plain,padded_name=pair.split('/')
        ax.plot(range(len(order)),values,'-o',color=color,label=f'{padded_name} / {plain}')
    ax.axhline(1,linestyle='--',color='#999');ax.set(title='Padding speedup · threshold 64',ylabel='Throughput ratio',xticks=range(len(order)),
        xticklabels=['1','same CPU','SMT','2 P','4 P','8 on 4 P','8 P','16','24','32']);ax.legend();write_figure(fig,folder,'false_sharing')
    fig,axes=plt.subplots(2,2,figsize=(11,6.8),layout='constrained',sharex=True);fig.suptitle('Update throughput with a concurrent reader')
    for n,axrow in zip((2,4),axes):
        for kind,ax in zip(('get','exact'),axrow):
            for c,color in COLORS.items():
                baseline_row=select(rows,counter=c,layout=f'scale{n}',threshold=64,frequency='none')[0]
                series=[baseline_row]+[select(rows,counter=c,layout=f'scale{n}',frequency=freq,read_kind=kind)[0] for freq in FREQ[1:]]
                ax.plot(range(5),[r['update_throughput_ratio'] for r in series],'-o',color=color,label=c)
            ax.axhline(1,color='#aaa',linestyle='--');ax.set(title=f'{n} updaters · {kind}',ylabel='Relative to update-only',xticks=range(5),xticklabels=FREQ)
    axes[0,0].legend(ncols=3,fontsize=8);write_figure(fig,folder,'read_tradeoff')
    fig,axes=plt.subplots(1,2,figsize=(10,4.4),layout='constrained');fig.suptitle('Reader latency · four updaters · mean per run, median across runs')
    for freq,ax in zip(('medium','continuous'),axes):
        for i,kind in enumerate(('get','exact')):
            values=[select(rows,counter=c,layout='scale4',read_kind=kind,frequency=freq)[0]['read_mean_ns_median'] for c in COLORS]
            ax.bar(x+(i-.5)*.35,values,.34,label=kind,color=('#648bb4','#cb8842')[i])
        ax.set_yscale('log');ax.set(title=f'{freq} reads',ylabel='Read latency (ns, log)',xticks=x,xticklabels=COLORS.keys());ax.legend()
    write_figure(fig,folder,'read_latency')

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--data',type=Path,default=LAB/'data');parser.add_argument('--figures',type=Path,default=LAB/'figures')
    args=parser.parse_args();plot(args.data,args.figures)
