"""Independent source-ink size/position checks, never a text-presence-only gate."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/prototype/minimal_reading'))
import ocr_test as ipc

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--attachments', type=Path, required=True)
    args = parser.parse_args()
    if not ipc.private_desktop():
        return 77
    image = args.attachments / '8fc8d0fa-2525-4b67-a860-e6912a12b0be-80d8988d-2018-4f03-8aa4-7030c5436a78.png'
    if not image.is_file():
        return 77
    assert hashlib.sha256(image.read_bytes()).hexdigest() == 'eab688a16d7a9a3949615b931610633991ce6977e3a998ba33e0a852451f4867'
    # Manually annotated word intervals on the supplied PNG. The source's
    # light cores independently establish actual glyph extents. Neither the
    # detector's rectangles nor this build's generated glyphs define truth.
    regions = [(103,65,332,120), (333,65,423,120), (424,65,675,120),
               (108,121,228,176), (233,121,349,176), (350,121,449,176), (451,121,491,176), (493,121,655,176),
               (190,177,284,230), (288,177,466,230), (468,177,577,230),
               (107,230,355,290), (357,230,435,290), (437,230,519,290), (521,230,677,290)]
    rgb = Image.open(image).convert('RGB')
    truth = []
    for left,top,right,bottom in regions:
        points = [(x,y) for y in range(top,bottom) for x in range(left,right) if min(rgb.getpixel((x,y))) >= 240]
        assert len(points) >= 8
        truth.append((min(x for x,y in points), min(y for x,y in points), max(x for x,y in points)+1, max(y for x,y in points)+1))
    references = ['Realizing','the','computer','asks','are','you','a','robot','cuz','maybe','hes','searching','for','his','family']
    passed, modes, checked = True, 0, 0
    # The wider exploratory sweep also retains two conflicting-recognition
    # cases. They are not a source-size oracle: their competing OCR tokens
    # already claim the same pixels before rasterization. Keep this gate on
    # independently matched caption words, across all five source sizes.
    variants = [(s,x,y) for s in (.75,1) for x,y in ((0,0),(64,256))]
    variants += [(1.25,648,256),(1.5,64,256),(2,64,256),(2,648,0)]
    for scale,x,y in variants:
        env = dict(os.environ, OKUREAD_TEST_CAPTION_SCALE=str(scale),
                   OKUREAD_TEST_FILE_AUGMENT=f'3840,2160,{x},{y},0,0,1,0')
        done = subprocess.run([str(args.build / 'oku_read_image_diagnostic.exe'), '--private-render',
                               str(image),'0','0','763','340',*references], env=env, capture_output=True,
                              creationflags=0x08000000, timeout=45)
        rows = [json.loads(s) for s in done.stdout.splitlines() if s.startswith(b'{')]
        for curved in (True,False):
            styles = [r for r in rows if r['event']=='offline_expected_ink_style' and r['curved_enabled']==curved
                      and 100*scale+x<=r['raster_bounds'][0]+r['raster_bounds'][2]/2<=680*scale+x
                      and 60*scale+y<=r['raster_bounds'][1]+r['raster_bounds'][3]/2<=290*scale+y]
            okay = done.returncode==0 and not done.stderr and len(styles)==15 and {r['index'] for r in styles}==set(range(15))
            for style in styles:
                index=style['index'];ref=truth[index];box=style['raster_bounds']
                width,height=(ref[2]-ref[0])*scale,(ref[3]-ref[1])*scale
                ratio=box[3]/height
                dx=abs(box[0]+box[2]/2-((ref[0]+ref[2])/2*scale+x))
                dy=abs(box[1]+box[3]/2-((ref[1]+ref[3])/2*scale+y))
                # Font substitution and CTC endpoint quantization have
                # bounded latitude; tiny, elongated, displaced or inverse
                # words fail even when their literal remains accessible.
                if style.get('has_outline'):
                    fg = style['source_foreground']
                    out = style.get('source_outline', 0)
                    color_ok = (min((fg >> 16) & 255, (fg >> 8) & 255, fg & 255) >= 200 and
                                max((out >> 16) & 255, (out >> 8) & 255, out & 255) <= 80 and
                                style['bright_pixels'] >= style['opaque_pixels'] * .55 and style['dark_pixels'] == 0)
                else:
                    color_ok = style['bright_pixels'] >= style['opaque_pixels'] * .9 and style['dark_pixels'] == 0
                good = (.7*height-2<=box[3]<=1.3*height+2 and dx<=max(4*scale,width*.12) and dy<=max(3*scale,height*.2)
                        and not style['displaced'] and style['opaque_pixels']>0 and color_ok)
                okay &= good
                checked += 1
                if not good:
                    print(json.dumps(dict(event='caption_source_size_failure',index=index,scale=scale,x=x,y=y,
                                          curved=curved,height_ratio=ratio,dx=dx,dy=dy,approximate=style['approximate'])),flush=True)
            modes += 1
            passed &= okay
            print(json.dumps(dict(event='caption_source_size',scale=scale,x=x,y=y,curved=curved,passed=bool(okay),words=len(styles))),flush=True)
    print(json.dumps(dict(event='caption_source_size_gate',passed=bool(passed),modes=modes,word_checks=checked,
                          native_raster=True,private_desktop=True,capture_used=False,images_saved=False,recognized_text_saved=False)),flush=True)
    return 0 if passed else 1

if __name__=='__main__':
    raise SystemExit(main())
