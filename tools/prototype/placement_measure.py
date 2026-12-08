"""Placement audit: drawn word ink against generated ground-truth ink boxes.

Runs two existing Release build directories (base, cand) on the generated pages of
the frozen file-fixture corpus (pages whose labels are tight PIL ink boxes with a
cap height). Each native host runs on a never-switched private desktop inside the
shared GPU lease (release_phase2_measure.run). The diagnostic prints one numeric
placement_word row per drawn word; label_metric links a label to its prediction.
Only numeric rows are kept: no recognized text or image is written.

  python -B tools/prototype/placement_measure.py run --base B --cand C --out DIR [--groups TUNE,HELD-OUT] [--pages a,b]
  python -B tools/prototype/placement_measure.py summary --out DIR
"""
import argparse,collections,gzip,hashlib,json,statistics,sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
import release_phase2_measure as m

def generated(p):
    words=p.get('words') or []
    return bool(words) and 'cap_height' in words[0]

def load(p):return json.loads(gzip.decompress(p.read_bytes()))

def run(args):
    m.BASE=Path(args.base);m.RELEASE=Path(args.cand);out=Path(args.out);out.mkdir(parents=True,exist_ok=True)
    groups=set(args.groups.split(',')) if args.groups else None
    names=set(args.pages.split(',')) if args.pages else None
    pages=[p for p in m.PAGES if generated(p) and (not groups or p['group'] in groups) and (not names or p['scene'] in names)]
    results=out/'results.json.gz';runs=load(results)['runs'] if results.exists() else []
    # Pin binaries and variant settings: resuming with a different build or
    # setting into the same directory is refused instead of mixed.
    identity=dict(base=hashlib.sha256((m.BASE/'oku_read_image_diagnostic.exe').read_bytes()).hexdigest(),
                  cand=hashlib.sha256((m.RELEASE/'oku_read_image_diagnostic.exe').read_bytes()).hexdigest(),variants=args.variants or '')
    pinned=out/'identity.json'
    if pinned.exists():assert json.loads(pinned.read_text())==identity,'Output directory belongs to another build or variant set.'
    else:pinned.write_text(json.dumps(identity,indent=1))
    done={(r['scene'],r['arm']) for r in runs}
    # --variants 'name=ENV:VALUE;ENV:VALUE,name2=...' runs the candidate build once per variant.
    variants={}
    for v in (args.variants.split(',') if args.variants else []):
        name,_,spec=v.partition('=');variants[name]=dict(x.split(':',1) for x in spec.split(';') if x)
    for i,p in enumerate(pages):
        tsv=p.get('tsv',str(Path(p['path']).with_suffix('.tsv')))
        arms=['base']+[v.split('=')[0] for v in variants] if variants else ['base','cand']
        for arm in (arms if i%2==0 else list(reversed(arms))):
            if (p['scene'],arm) in done:continue
            flags=dict(OKUREAD_TEST_VERIFIED_CACHE='0',OKUREAD_TEST_PLACEMENT_ROWS='1',OKUREAD_TEST_LABEL_TSV=tsv)
            flags.update(variants.get(arm,{}))
            r=m.run(out,p,arm,flags,1,baseline=arm=='base')
            placement={};labels=[]
            for row in r['rows']:
                e=row.get('event')
                if e=='placement_word':placement.setdefault(row['raw_index'],row)
                elif e=='label_metric':labels.append(row)
            assert labels and placement,(p['scene'],arm,'no label or placement rows')
            runs.append(dict(scene=p['scene'],group=p['group'],arm=arm,labels=labels,placement=list(placement.values())))
            m.save(results,dict(runs=runs))
    summary(args)

_tight={}
def tight_boxes(page):
    """Label boxes tightened to the generated page's own ink (any pixel at least a
    quarter of the way from the local background to the word's darkest/lightest
    pixel). PIL textbbox is about 0.05H loose horizontally. Generated fixtures only."""
    if page['scene'] in _tight:return _tight[page['scene']]
    from PIL import Image
    im=Image.open(page['path']).convert('L');W,H=im.size;px=im.load();out=[]
    for w in page['words']:
        x0,y0,x1,y1=[int(round(v)) for v in w['box']]
        ring=[px[x,y] for x in range(max(0,x0-3),min(W,x1+3)) for y in (max(0,y0-3),min(H-1,y1+2))]
        bg=statistics.median(ring) if ring else 255
        inside=[px[x,y] for y in range(max(0,y0),min(H,y1)) for x in range(max(0,x0),min(W,x1))]
        far=max((abs(v-bg) for v in inside),default=0)
        if far<24:out.append([x0,y0,x1,y1]);continue
        xs=[];ys=[]
        for y in range(max(0,y0-2),min(H,y1+2)):
            for x in range(max(0,x0-2),min(W,x1+2)):
                if abs(px[x,y]-bg)>=.25*far:xs.append(x);ys.append(y)
        out.append([min(xs),min(ys),max(xs)+1,max(ys)+1] if xs else [x0,y0,x1,y1])
    _tight[page['scene']]=out;return out

def errors(page,run,tight=True):
    """One error row per label whose literal was read exactly; None ink means undrawn."""
    drawn={w['raw_index']:w for w in run['placement']};rows=[];boxes=tight_boxes(page) if tight else None
    for l in run['labels']:
        if not l['matched']:continue
        x0,y0,x1,y1=boxes[l['index']] if tight else page['words'][l['index']]['box'];h=max(1,y1-y0)
        w=drawn.get(l['prediction_index'])
        if not w or w['ink'][2]<=0:rows.append(dict(index=l['index'],drawn=False,y=(y0+y1)/2,h=h));continue
        ix,iy,iw,ih=w['ink'];bx,by,bw,bh=w['box']
        # Round 10: the reading target (what a screen reader and the pointer get);
        # rows from builds before it carry none, and their target was the box.
        tx,ty,tw,th=w.get('target',w['box'])
        rows.append(dict(index=l['index'],drawn=True,y=(y0+y1)/2,h=h,approximate=w['approximate'],displaced=w['displaced'],
            target_edge=max(abs(tx-x0),abs(tx+tw-x1),abs(ty-y0),abs(ty+th-y1))/h,target_height=th/h,
            target_cuts=x0<tx-1 or y0<ty-1 or x1>tx+tw+1 or y1>ty+th+1,
            px_edge=max(abs(ix-x0),abs(ix+iw-x1),abs(iy-y0),abs(iy+ih-y1)),
            fit_edge=max(abs(bx-x0),abs(bx+bw-x1),abs(by-y0),abs(by+bh-y1))/h,
            paint_edge=max(abs(ix-bx),abs(ix+iw-bx-bw),abs(iy-by),abs(iy+ih-by-bh))/h,
            left=(ix-x0)/h,right=(ix+iw-x1)/h,top=(iy-y0)/h,bottom=(iy+ih-y1)/h,
            cx=(ix+iw/2-(x0+x1)/2)/h,cy=(iy+ih/2-(y0+y1)/2)/h,height=ih/h,width=iw/max(1,x1-x0)))
    return rows

def line_spread(rows):
    """Median per-row range of signed bottom error: line-mates should share an offset."""
    d=sorted((r for r in rows if r['drawn']),key=lambda r:(r['y'],r['index']));spreads=[];row=[]
    for r in d+[None]:
        if r is None or (row and abs(r['y']-row[0]['y'])>.5*row[0]['h']):
            if len(row)>=3:spreads.append(max(x['bottom'] for x in row)-min(x['bottom'] for x in row))
            row=[]
        if r is not None:row.append(r)
    return round(statistics.median(spreads),4) if spreads else None

def stats(rows):
    d=[r for r in rows if r['drawn']]
    if not d:return dict(labels=len(rows),drawn=0)
    q=lambda k,f:round(f([abs(r[k]) for r in d]),4)
    p95=lambda v:sorted(v)[min(len(v)-1,int(.95*len(v)))]
    edge=lambda r:max(abs(r['left']),abs(r['right']),abs(r['top']),abs(r['bottom']))
    return dict(labels=len(rows),drawn=len(d),approximate=sum(r['approximate'] for r in d),displaced=sum(r['displaced'] for r in d),
        **{f'{k}_median':q(k,statistics.median) for k in ['left','right','top','bottom','cx','cy']},
        **{f'{k}_p95':q(k,p95) for k in ['left','right','top','bottom','cx','cy']},
        **{f'{k}_signed_median':round(statistics.median(r[k] for r in d),4) for k in ['left','right','top','bottom']},
        height_ratio_median=round(statistics.median(r['height'] for r in d),4),
        shifted_015=round(sum(edge(r)>.15 for r in d)/len(d),4),shifted_025=round(sum(edge(r)>.25 for r in d)/len(d),4),
        vertical_010=round(sum(abs(r['cy'])>.10 for r in d)/len(d),4),
        px_edge_median=statistics.median(r['px_edge'] for r in d),px_edge_over2=round(sum(r['px_edge']>2 for r in d)/len(d),4),
        fit_edge_over025=round(sum(r['fit_edge']>.25 for r in d)/len(d),4),paint_edge_over025=round(sum(r['paint_edge']>.25 for r in d)/len(d),4),
        # Round 10: the reading target against the true letters: an edge more than a
        # quarter of their height away, its height in letter heights, and targets that
        # leave more than a pixel of the letters outside (the pointer misses them).
        target_edge_over025=round(sum(r.get('target_edge',r['fit_edge'])>.25 for r in d)/len(d),4),
        target_height_ratio_median=round(statistics.median(r.get('target_height',1.0) for r in d),4),
        target_cuts_letters=round(sum(bool(r.get('target_cuts')) for r in d)/len(d),4))

def weights(page,run,into):
    """Round 10 (Neon's line): drawn weight tier against each generated word's font.
    tiers = drawn words per tier (Regular, Semibold, Bold, Black); a neighbour break
    is two x-adjacent labels of the same font and size on one row drawn in different
    tiers (same-style words should share one weight)."""
    drawn={w['raw_index']:w for w in run['placement']};items=[]
    for l in run['labels']:
        if not l['matched']:continue
        w=drawn.get(l['prediction_index'])
        if not w or w['ink'][2]<=0:continue
        lw=page['words'][l['index']];f=str(lw.get('font','?'));t=w['weight_tier']
        cell=into.setdefault(f,dict(tiers=[0,0,0,0],neighbour_pairs=0,neighbour_breaks=0));cell['tiers'][t]+=1
        x0,y0,x1,y1=lw['box'];items.append((y0,y1,x0,f,t,lw['cap_height']))
    rows=[]
    for it in sorted(items,key=lambda t:((t[0]+t[1])/2,t[2])):
        for row in rows:
            a=row[0]
            if min(it[1],a[1])-max(it[0],a[0])>=.5*min(it[1]-it[0],a[1]-a[0]) and abs(it[5]-a[5])<=.2*a[5]:row.append(it);break
        else:rows.append([it])
    for row in rows:
        row.sort(key=lambda t:t[2])
        for a,b in zip(row,row[1:]):
            if a[3]==b[3]:into[a[3]]['neighbour_pairs']+=1;into[a[3]]['neighbour_breaks']+=a[4]!=b[4]

def summary(args):
    out=Path(args.out);runs=load(out/'results.json.gz')['runs'];page={p['scene']:p for p in m.PAGES}
    by=collections.defaultdict(list);paired=collections.Counter();spread=collections.defaultdict(list);matched=collections.Counter()
    per={(r['scene'],r['arm']):errors(page[r['scene']],r) for r in runs}
    for (scene,arm),rows in per.items():
        g=page[scene]['group'];by[(arm,g)]+=rows;by[(arm,'ALL')]+=rows
        matched[arm]+=len(rows);sp=line_spread(rows)
        if sp is not None:spread[arm].append(sp)
        for x in rows:
            w=page[scene]['words'][x['index']];cap=w['cap_height']
            by[(arm,'cap<=10' if cap<=10 else 'cap11-20' if cap<=20 else 'cap>20')].append(x)
            by[(arm,'font:'+str(w.get('font','?')))].append(x)
        if arm!='base' and (scene,'base') in per:
            base={x['index']:x for x in per[(scene,'base')]}
            for x in rows:
                y=base.get(x['index'])
                if not y:continue
                if y['drawn'] and x['drawn']:
                    e=lambda r:max(abs(r['left']),abs(r['right']),abs(r['top']),abs(r['bottom']))
                    paired[arm+' better' if e(x)<e(y)-.02 else arm+' worse' if e(x)>e(y)+.02 else arm+' same']+=1
                    continue
                else:paired[f'{arm} drawn_base_{y["drawn"]}_cand_{x["drawn"]}']+=1
    # Common cohort: labels read exactly and drawn in EVERY arm of the same
    # scene, so geometry-driven label linking cannot change the denominator.
    common=collections.defaultdict(list)
    for scene in {sc for sc,_ in per}:
        arms=[a for (sc,a) in per if sc==scene]
        keep=set.intersection(*[{x['index'] for x in per[(scene,a)] if x['drawn']} for a in arms])
        for a in arms:
            rows=[x for x in per[(scene,a)] if x['index'] in keep]
            common[a]+=rows
            common[a+'/fitted']+=[x for x in rows if not x['approximate']]
            common[a+'/approximate']+=[x for x in rows if x['approximate']]
    weight={}
    for r in runs:
        if 'weight_tier' in (r['placement'][0] if r['placement'] else {}):weights(page[r['scene']],r,weight.setdefault(r['arm'],{}))
    result=dict(common_cohort={k:stats(v) for k,v in sorted(common.items())},matched_labels=dict(matched),page_line_bottom_spread_median={a:round(statistics.median(v),4) for a,v in spread.items()},groups={f'{a}/{g}':stats(v) for (a,g),v in sorted(by.items())},paired_edge_error=dict(paired),
                weights={a:dict(sorted(v.items())) for a,v in sorted(weight.items())})
    (out/'summary.json').write_text(json.dumps(result,indent=1),encoding='utf-8');print(json.dumps(result,indent=1))

if __name__=='__main__':
    a=argparse.ArgumentParser();a.add_argument('mode',choices=['run','summary']);a.add_argument('--base');a.add_argument('--cand')
    a.add_argument('--out',required=True);a.add_argument('--groups');a.add_argument('--pages');a.add_argument('--variants');args=a.parse_args()
    run(args) if args.mode=='run' else summary(args)
