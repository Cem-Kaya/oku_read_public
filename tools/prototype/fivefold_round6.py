"""Round 6 private-desktop numeric runs. Each host acquires the GPU lease."""
import hashlib,json,secrets,sys
from pathlib import Path
import fivefold_round5a as h
R=h.R; E=R/'evidence/fivefold-round6-20261112'; B=h.B
h.E=E
PAGES=h.PAGES
if (E/"corpus.json").exists():PAGES+=json.loads((E/"corpus.json").read_text())["pages"]
if (E/"held3-menu-supplement.json").exists():PAGES+=json.loads((E/"held3-menu-supplement.json").read_text())["pages"]
CONFIG=dict(OKUREAD_TEST_TREE_BOXES='1',OKUREAD_TEST_CASCADE_THRESHOLD='100',OKUREAD_TEST_CASCADE_DILATION='1',OKUREAD_TEST_CASCADE_HALO='64',OKUREAD_TEST_CASCADE_AREA='850',OKUREAD_TEST_CASCADE_V3='1',OKUREAD_TEST_CASCADE_TALL='96')
def main():
 mode=sys.argv[1]; out=E/mode;out.mkdir();runs=[]
 result=dict(source=__import__('subprocess').check_output(['git','rev-parse','HEAD'],text=True).strip(),binary_hashes={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in B.glob('*.exe')},config=CONFIG,runs=runs)
 pages=[p for p in PAGES if p['group']=='TUNE'] if mode.startswith('tune') else PAGES
 if mode.startswith('frozen'):pages=[p for p in PAGES if p['group']!='TUNE']
 if mode=='diagnosis':pages=[p for p in PAGES if p['scene'] in ['play_menu-45c17530','play_menu-8a5ac606','h_live5120']]
 if mode.startswith('raster'):pages=[p for p in PAGES if p['scene'] in ['tune-10','held-out-10']]
 if mode.startswith('menu-'):pages=[p for p in PAGES if p['scene'].startswith('held3-menu-')]
 if mode=='tree-held3':pages=[p for p in PAGES if p['group']=='HELD3']
 if mode.startswith('guard-force'):pages=[p for p in PAGES if p['scene']=='tune-00']
 if mode=='smoke':pages=[p for p in PAGES if p['scene'] in ['sparse','tune-10','dense']]
 arms=['control','cascade'] if 'route' not in mode else ['control','route24','route32','route40','route48']
 if mode in ['frozen-route48','menu-route']:arms=['control','route48']
 if mode=='tree-held3':arms=['control','tree']
 if mode.startswith('raster'):arms=['control','route48','small']
 for p in pages:
  key=secrets.token_hex(32)
  for arm in arms:
   env=dict(CONFIG,OKUREAD_TEST_WORD_AUDIT='1',OKUREAD_TEST_QUALITY_ONLY='0' if mode.startswith('raster') else '1',OKUREAD_TEST_WORD_COMPARISON_KEY=key,OKUREAD_TEST_LABEL_TSV=p.get('tsv',str(Path(p['path']).with_suffix('.tsv'))) if p['group']!='LEGACY' or 'tsv' in p else '')
   if 'route' in mode:env.update(OKUREAD_TEST_CASCADE='0',OKUREAD_TEST_SIZE_ROUTING=str(int(arm!='control')),OKUREAD_TEST_ROUTE_HEIGHT=arm[5:] if arm!='control' else '24')
   if mode.startswith('raster'):env.update(OKUREAD_TEST_CASCADE='0',OKUREAD_TEST_SIZE_ROUTING=str(int(arm=='route48')),OKUREAD_TEST_ROUTE_HEIGHT='48',OKUREAD_TEST_RECOGNIZER_TIER='small' if arm=='small' else 'medium')
   if mode=='tree-held3':env.update(OKUREAD_TEST_CASCADE='0',OKUREAD_TEST_TREE_BOXES=str(int(arm=='tree')),OKUREAD_TEST_DETECTOR_AUDIT='1')
   if mode.startswith('guard-force'):env.update(OKUREAD_TEST_FORCE_CROP_RERUN='1')
   if mode=='diagnosis':env.update(OKUREAD_TEST_CASCADE_V3='0',OKUREAD_TEST_CASCADE_EVIDENCE='1',OKUREAD_TEST_DETECTOR_AUDIT='1')
   runs.append(h.run(out,p,arm,env));(out/'results.json').write_text(json.dumps(result,separators=(',',':')))
if __name__=='__main__':main()
