from pathlib import Path
import json,subprocess,sys
from PIL import Image
Y=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(Y/'tools/prototype/minimal_reading'))
import ocr_test as ipc
if not ipc.private_desktop():raise SystemExit(77)
image=Path(sys.argv[2])
exe=Path(sys.argv[1]);labels=['CAN','JUST','STAND','THERE','AND']
done=subprocess.run([str(exe),'--private-render',str(image),'0','0','483','178',*labels],capture_output=True,creationflags=0x08000000,timeout=75)
assert done.returncode==0,'diagnostic_failed'
rows=[json.loads(line) for line in done.stdout.decode('utf-8-sig').splitlines() if line.startswith('{')]
for row in rows:print(json.dumps(row),flush=True)
# Independent, manually assigned word intervals on the supplied source crop.
# Only source foreground coordinates are measured; no recognized text or image
# is written. The guard rejects the first candidate's oversized recovered boxes.
rgb=Image.open(image).convert('RGB');boundaries=[64,122,194,284,382,440];truth=[]
for i in range(5):
 points=[(x,y) for y in range(82,110) for x in range(boundaries[i],boundaries[i+1]) if min(rgb.getpixel((x,y)))>=231]
 assert len(points)>=8,'source_label_missing'
 truth.append((min(x for x,y in points),min(y for x,y in points),max(x for x,y in points)+1,max(y for x,y in points)+1))
passed=True
for curved in [True,False]:
 tokens=[r for r in rows if r['event']=='offline_expected_token' and r['curved_enabled']==curved]
 boxes=[r for r in rows if r['event']=='offline_drawn_expected_box' and r['curved_enabled']==curved]
 render=[r for r in rows if r['event']=='offline_file_render' and r['curved_enabled']==curved]
 passed &= len(tokens)==5 and all(all(r[k] for k in ['recognized','readable','drawable','positioned']) for r in tokens)
 passed &= len(boxes)==5 and len(render)==1 and render[0]['surviving_known_tokens']==5
 for box in boxes:
  measured=(box['x'],box['y'],box['x']+box['width'],box['y']+box['height']);expected=truth[box['index']]
  error=max(abs(a-b) for a,b in zip(measured,expected))
  print(json.dumps(dict(event='caption_box_oracle',index=box['index'],curved=curved,coordinate_error=error,tolerance=3)),flush=True)
  passed &= error<=3
print(json.dumps(dict(event='caption_render_gate',passed=bool(passed),curved_modes=2,independent_source_intervals=True,images_saved=False,recognized_text_saved=False)),flush=True)
raise SystemExit(0 if passed else 1)
