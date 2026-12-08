"""Opt-in regression matrix for every retained owner image, RAM-only pixels.

Run only under OkuRead's never-switched private-desktop host. A baseline run
records numeric states and text digests, not recognized text. Absolute target
misses stay visible even when a candidate passes the separate regression gate.
"""
from pathlib import Path
import argparse
import hashlib
import json
import os
import subprocess
import sys
import time
from PIL import Image

sys.path.insert(0, str(Path(__file__).parent / 'minimal_reading'))
import ocr_test as ipc

PREFIX = '8fc8d0fa-2525-4b67-a860-e6912a12b0be-'
# Expected strings are owner-supplied fixture labels, never OCR output.
ANNOTATED = {
 'b905c0f4-6849-4444-9aab-67ec9c354e2d': ('pause_menu', ['Paused','Resume','Settings','Tank','Menu','Desktop']),
 'f94527f9-40b4-41b9-a4f6-50fa93965d71': ('pause_menu', ['Paused','Resume','Settings','Tank','Menu','Desktop']),
 '45c17530-1ca5-4152-a23a-2b1b4ea2560d': ('play_menu', ['Play','Settings','Meow']),
 '8a5ac606-9753-4aeb-ba72-2c1f0cd3fc20': ('play_menu', ['Play','Settings','Meow']),
 '1c371522-343f-42e7-a35c-9392e7269d3c': ('menu_full_frame', ['Play','Settings','Meow','Quit']),
 '3d4ce998-3cfa-4d7f-aacf-1c9cf23911ad': ('title', ['MEWGENICS']),
 'c0fab0ff-fd50-49e1-9f63-bc2a2903397d': ('title', ['MEWGENICS']),
 'cebd8cab-918e-4900-89f9-108f5bedb8cf': ('caption_words', ['CAN','JUST','STAND','THERE','AND']),
 '86eeb74e-79eb-4fd9-bf05-b05c7c180300': ('caption_browser_frame', ['CAN','JUST','STAND','THERE','AND']),
 '64d0e0a4-2922-4869-bbbd-2b1ef0b96e71': ('turkish_caption', ['kendine','diva','diyen','kız','ile','buluşma']),
 '4793d567-d5c4-45f5-aaa3-54dcf1c9e217': ('small_video_titles', ['What','Hackers','Built','SpacetimeDB','PODCAST']),
 'fd39cbcc-16c3-4386-8c43-5ebecd7d6d9b': ('reading_continuation', ['Fresh','OCR','neural','inference','rejected']),
 '383f5547-66f2-4d27-9fbe-a766b3ff2fd6': ('slanted_thumbnail', ['ANTALYA','ADANA','ADIYAMAN']),
 '14affff9-f377-438d-a0a7-eac49326d13c': ('slanted_page', ['ANTALYA','ADANA','ADIYAMAN']),
 'b46b5dec-3709-4caf-bbfc-bd6661a838a3': ('slanted_owner_frame', ['ANTALYA','ADANA','ADIYAMAN']),
 # Compound labels retain the recognizer's joined punctuation chunks. The
 # heading-specific location oracle separately accepts split word forms.
 '2ce579c6-4549-4073-a41f-7a2dc99b88af': ('orange_heading_slide', ['GRADINGBY','DOMAIN']),
 '674c2d31-caa7-48c0-a7a6-b3dfb5325baa': ('orange_heading_browser', ['GRADINGBY','DOMAIN']),
 'a0238f23-3660-4811-9c55-185c4e916ed6': ('orange_heading_crop', ['GRADINGBY','DOMAIN']),
}

def variants(w, h):
    yield 'original', 1., None
    for name, scale in [('zoom_out', .75), ('zoom_in', 1.25), ('zoom_2', 2.), ('zoom_display', 2.56)]:
        if w*scale <= 8192 and h*scale <= 8192:
            yield name, scale, None
    for name, canvas in [
        ('phase', (w,h,0,0,.375,-.375,1,0)),
        ('pan', (w+137,h+83,137,83,0,0,1,0)),
        ('tile_placement', (w+827,h+129,827,129,0,0,1,0)),
        ('edge_crop', (w-8,h-8,-4,-4,0,0,1,0)),
        ('lower_contrast', (w,h,0,0,0,0,.9,0)),
        ('higher_contrast', (w,h,0,0,0,0,1.1,0)),
        ('tilt_left', (w+160,h+160,80,80,0,0,1,-3)),
        ('tilt_right', (w+160,h+160,80,80,0,0,1,3)),
    ]:
        if 1 <= canvas[0] <= 8192 and 1 <= canvas[1] <= 8192:
            yield name, 1., ','.join(map(str,canvas))

def main():
    p = argparse.ArgumentParser()
    p.add_argument('--build', type=Path, required=True)
    p.add_argument('--attachments', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--baseline', type=Path)
    p.add_argument('--families', default='all')
    p.add_argument('--variants', default='all')
    p.add_argument('--start', type=int, default=0)
    p.add_argument('--count', type=int, default=10000)
    args = p.parse_args()
    if not ipc.private_desktop():
        return 77
    assert not args.output.exists(), 'Never overwrite prior evidence.'
    families=set(args.families.split(',')); selected_variants=set(args.variants.split(','))
    inputs=[]; seen={}
    for image in sorted(args.attachments.glob(PREFIX+'*.png')):
        suffix=image.stem[len(PREFIX):]
        family, expected=ANNOTATED.get(suffix,('additional_report_reference',[]))
        if families!={'all'} and family not in families:
            continue
        digest=hashlib.sha256(image.read_bytes()).hexdigest()
        if digest in seen:
            seen[digest]['aliases'].append(image.name)
            continue
        with Image.open(image)as im:w,h=im.size
        item=dict(image=str(image),aliases=[],family=family,expected=expected,input_sha256=digest,width=w,height=h)
        seen[digest]=item;inputs.append(item)
    jobs=[]
    for item in inputs:
        for name,scale,transform in variants(item['width'],item['height']):
            if selected_variants=={'all'} or name in selected_variants:
                jobs.append((item,name,scale,transform))
    jobs=jobs[args.start:args.start+args.count]
    assert jobs
    baseline={}
    if args.baseline:
        prior=json.loads(args.baseline.read_text())
        baseline={r['key']:r for r in prior['results']}
    results=[]; regression_ok=True
    facts=dict(schema=1,inputs=inputs,results=results,baseline=str(args.baseline)if args.baseline else None,
               private_desktop=True,actual_os_capture=False,pixel_cache_used=False,images_saved=False,recognized_text_saved=False,
               start=args.start,selected_jobs=len(jobs),complete=False,regression_passed=False)
    def save():args.output.write_text(json.dumps(facts,indent=2))
    save()
    for item,name,scale,transform in jobs:
        env=dict(os.environ,OKUREAD_TEST_VERIFIED_CACHE='0',OKUREAD_TEST_CAPTION_SCALE=str(scale))
        env.pop('OKUREAD_TEST_FILE_AUGMENT',None)
        if transform:env['OKUREAD_TEST_FILE_AUGMENT']=transform
        command=[str(args.build/'oku_read_image_diagnostic.exe'),'--private-render',item['image'],'0','0',
                 str(item['width']),str(item['height']),*item['expected']]
        begin=time.perf_counter()
        done=subprocess.run(command,capture_output=True,timeout=140,creationflags=0x08000000,env=env)
        assert done.returncode==0 and not done.stderr,(item['family'],name,done.returncode)
        rows=[json.loads(s)for s in done.stdout.decode('utf-8-sig').splitlines()if s.startswith('{')]
        for curved in (True,False):
            selected=[r for r in rows if r.get('curved_enabled')==curved]
            digest=next(r['sha256']for r in selected if r['event']=='offline_reading_digest')
            coverage=next(r for r in selected if r['event']=='offline_native_coverage')
            ocr=next(r for r in selected if r['event']=='offline_file_ocr')
            render=next(r for r in selected if r['event']=='offline_file_render')
            assert ocr['complete']and render['complete']and ocr['detector_calls']>0
            tokens={r['index']:r for r in selected if r['event']=='offline_expected_token'}
            boxes={i:[r for r in selected if r['event']=='offline_native_expected_box'and r['index']==i]for i in tokens}
            styles={i:[r for r in selected if r['event']=='offline_expected_ink_style'and r['index']==i]for i in tokens}
            exports={r['index']:r for r in selected if r['event']=='offline_expected_export'}
            states=[]
            for i,t in tokens.items():
                painted=any(s['raster_bounds'][2]>0 and s['raster_bounds'][3]>0 for s in styles[i])
                reason='rendered'if painted else 'ocr_miss'if not t['readable']else 'fit_refusal'if not t['drawable']else 'export_omission'if not boxes[i]else 'reading_only_export'if not any(b['drawable']for b in boxes[i])else 'raster_omission'
                states.append(dict(index=i,recognized=t['recognized'],readable=t['readable'],fitted_drawable=t['drawable'],
                                   positioned=bool(boxes[i]),painted=painted,status=reason,export=exports.get(i)))
            key=f"{item['input_sha256']}:{name}:{curved}"
            record=dict(key=key,family=item['family'],input_sha256=item['input_sha256'],variant=name,scale=scale,
                        transform=transform,curved=curved,reading_digest=digest,coverage=coverage,states=states,
                        drawn_words=render['planned_words'],alpha_pixels=render['alpha_pixels'],
                        detector_calls=ocr['detector_calls'],recognizer_calls=ocr['recognizer_calls'],
                        all_expected_painted=all(s['painted']for s in states)if states else None,
                        diagnostic_elapsed_ms=round((time.perf_counter()-begin)*1000,3))
            okay=True
            if args.baseline:
                old=baseline[key]
                # Confidence and internal line IDs are part of the digest. Keep
                # it and the aggregate counts for diagnosis while scoring the
                # labelled word outcomes against the frozen baseline.
                previous = {state['index']: state for state in old['states']}
                assert previous.keys() == tokens.keys()
                for after in states:
                    before = previous[after['index']]
                    for field in ('recognized', 'readable', 'positioned', 'painted'):
                        okay &= not before[field] or after[field]
            record['regression_passed']=bool(okay)if args.baseline else None
            regression_ok &= okay;results.append(record);save()
            print(json.dumps(dict(event='manual_image_variant',family=item['family'],variant=name,curved=curved,
                                  regression_passed=record['regression_passed'],states=[dict(index=s['index'],status=s['status'])for s in states])),flush=True)
    facts.update(complete=True,regression_passed=bool(regression_ok)if args.baseline else None,
                 absolute_missing_targets=sum(not s['painted']for r in results for s in r['states']),
                 absolute_readable_without_drawing=sum(s['readable']and not s['painted']for r in results for s in r['states']))
    save()
    print(json.dumps(dict(event='manual_image_augmentation',complete=True,cases=len(results),
                          regression_passed=facts['regression_passed'],absolute_missing_targets=facts['absolute_missing_targets'],
                          absolute_readable_without_drawing=facts['absolute_readable_without_drawing'])),flush=True)
    return 0 if regression_ok else 1

if __name__=='__main__':raise SystemExit(main())
