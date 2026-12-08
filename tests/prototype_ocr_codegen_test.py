"""Regenerate pinned GPU source on Z: and verify the checked-in bytes."""
import contextlib
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import re
import shutil
import uuid


def cpp_tokens(code):
    expression = r'''(?P<comment>//[^\n]*|/\*.*?\*/)|(?P<token>"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|\w+|[^\s])'''
    return [match.group('token') for match in re.finditer(expression, code, re.S) if match.group('token')]


def main():
    repo = Path(__file__).resolve().parents[1]
    run = Path(r'Z:\Projects\OkuRead\local-work-data\evidence') / ('ocr-codegen-' + uuid.uuid4().hex)
    run.mkdir(parents=True)
    for relative in ('provenance.json', 'src/cuda/uct_kernels.cu', 'src/cuda/uct_validation_kernels.cuh'):
        destination = run / 'third_party/okuflow' / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(repo / 'third_party/okuflow' / relative, destination)
    (run / 'cuda').mkdir()
    spec = importlib.util.spec_from_file_location('okuread_ocr_codegen', repo / 'tools/generate_ocr_port.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    module.ROOT = run
    with contextlib.redirect_stdout(io.StringIO()):
        module.main()
    generated = (run / 'cuda/prototype_ocr.cu').read_text(encoding='utf-8')
    first_bytes = (run / 'cuda/prototype_ocr.cu').read_bytes()
    # Regenerate into another root too: paths and previous output must not
    # influence generated content.
    repeat = run / 'repeat'
    shutil.copytree(run / 'third_party', repeat / 'third_party')
    (repeat / 'cuda').mkdir()
    module.ROOT = repeat
    with contextlib.redirect_stdout(io.StringIO()):
        module.main()
    deterministic = first_bytes == (repeat / 'cuda/prototype_ocr.cu').read_bytes()
    current = (repo / 'cuda/prototype_ocr.cu').read_bytes()
    matches_source = first_bytes == current
    expected = cpp_tokens(current.decode('utf-8'))
    guards = ('q.internalEdges=straight_eligible?4:0;', 'const bool strict_foreground=',
              'if(!(cv & 0x40u))return false;', 'frame.width>65536 || frame.height>65536',
              'const bool is_compat = px && color_policy::Compatible(px, ink_color);',
              'void connectLocal(', 'void connectBorder(', 'void momentsFast(',
              'void axesFromRoots(', 'void extentsFast(', 'void boxesFromRoots(', 'void emitFromRoots(',
              'strict_requested && (search[i].internalEdges & foreground_band_fit)!=0',
              'coreSupported=total>=8 && mass>=total*.55;',
              'if(!supported)return false;',
              'coreMargin=max(2,int(ceil((mb-mt+1)*.08)));',
              'coreLeft=min(coreLeft,max(0,int(floor(first/step))));',
              'k%columns>=protected_left && k%columns<=protected_right',
              'const bool recover_peripheral=recover_edge_background && (search[i].internalEdges & peripheral_scene_fit)!=0;',
              'if (!out[i].propagationComplete) return;',
              'if(recover_peripheral && (!coreSupported || coreBottom-coreTop+1<10))return;',
              'const bool foreign_body=recover_peripheral && coreSupported && !compatible &&',
              'if(foreign_body && !outline_fill)atomicExch(&usable,0);',
              'void outlineFills(', 'void OutlineFills(', 'outline_fill_fit)!=0;',
              'a.detached=(search[i].internalEdges & no_detached_ink_fit)==0;',
              'ringCounts[0]>=8 && ringCounts[0]*10>=ringCounts[1]*7',
              'if((77*core[0]+150*core[1]+29*core[2])/256-paper_luma>=24)',
              'measured.foreground[channel]=core[channel];',
              'inkUfPropagate<unsigned>(cell,',
              'inkUfPropagate<unsigned short>(cell,',
              'void inkUfJoin(',
              '(mb-mt+1) * step * .3',
              'else if (rb < mt && rt > 0 && rb - rt + 1 <= limit && top - rb - 1 <= limit) { if (markFirst < 0) markFirst = rt; markLast = rb; }',
              'else if (rb < mt) markFirst = -1;',
              'if (rt >= 0 && rb < mt && rm > mass * .3) markFirst = -1;',
              'else { checkLeft = max(0, markLeft - 1); checkRight = min(columns - 1, markRight + 1); }',
              'for (int k = t; k < gapWide * (top - 1 - markLast); k += 256)',
              'if (!(((labels & 16u) || sides == 0) && (sides & 3) != 3 && (sides & 12) != 12)) atomicExch(&markBlocked, 1);',
              '{ if (y < top - 1) noise += (rows[y] >> 15) & counted; --y; ++clear; }',
              'if (y >= lowest) noise += (rows[y] >> 15) & counted;',
              'for (int k = t; k < wide * (markLast - markFirst + 1); k += 256)',
              'if (iv < top) { atomicMin(&markLeft, iu); atomicMax(&markRight, iu); continue; }',
              'else if (a.detached && step == 1 && !strict_requested && right >= left && top == bodyTop && top > 1)',
              'if (!strict_foreground || !kept || inkAt(iu, iv)) { atomicOr(rows + iv, foreign); continue; }',
              'else if (polarity ? v <= eighth : v >= eighth) atomicAdd(rows + iv, 1 << 15);',
              'if (own && y >= lowest && last - first + 1 <= limit && weight <= bodyMass * .3 && widest * 10 < span * 9 && noise <= 2 * weight + 2)',
              '{ markFirst = first; markLast = last; checkLeft = left; checkRight = right; }',
              'atomicAdd(tint + 7, 1);',
              'atomicMax(&markRun, run);',
              'if (!markBlocked && markRun <= bodyRows + 2 && along > 0 && along * 4 >= tint[7] && off <= fmax(8.0 * tint[3], .5 * reached))',
              'refineFit = 1; edgeL = edgeT = 0x7fffffff; edgeR = edgeB = -0x7fffffff;',
              'constexpr double trailingPad = 0.4;',
              'const auto retainedBit = [&](int gu, int gv) {',
              'const auto exteriorCell = [&](int gu, int gv) {',
              'const double s = fmax(-0.38, fmin(0.38, (e0 * d0 - e2 * d2) / denom));',
              'if (bright_core && !strict_requested && step == 1)',
              'if (brightMid(iu, iv, allowCtH)) atomicOr(rows + slot, 1);',
              'if (brightMid(iu, iv, allowCtV)) atomicOr(rows + slot, 1);',
              'const int maxGapB = a.detached ? 1 : 0;',
              'if (step > 1 && !neighborExterior)',
              'if (!neighborExterior && fringeAt(du + ddu, dv + ddv, allowClearType))',
              'const double det = jxu * jyv - jxv * jyu;',
              'nv0 = v0 >= 1.0 ? fmax(1.0, nv0) : fmax(0.0, nv0);',
              'nv1 = v1 <= a.height - 1.0 ? fmin(a.height - 1.0, nv1) : fmin(a.height, nv1);',
              'double partial=0;int number=0;',
              'partial+=__shfl_down_sync(0xffffffffu,partial,step);',
              'void proposalUnion(', 'void proposalInit(', 'void proposalConnectLocal(', 'void proposalBounds(',
              'void proposalTall(', 'void TallComponents(', 'void SlotBorder(', 'void SlotBorders(',
              'void statusAndConnectLocal(', 'void atlasSlots(', 'void AtlasSlots(',
              'void atlasSlot(', 'int divisor)',
              "if(!isolated || !parallel || parallel[0]!='0')boxesParallel",
              "ribbon_offsets!=nullptr,!isolated || !tree || tree[0]!='0');",
              "if(!isolated || !parallel_ribbons || parallel_ribbons[0]!='0')fitRibbonsParallel",
              "fit.inkArea = area;",
              "fit.inkEdges = edges;",
              "fit.sampleStep = step;",
              "measured.has_outline=1;",
              "const bool chromatic_outlined=c.valid && c.has_outline && fg_chroma>=60;",
              "off_segment(core,dark_ref,bright_ref)>=55.0")
    missing = [guard for guard in guards if guard not in generated]
    # A solid mark is judged on its own rows: its last row never comes from the body's top.
    if 'markLast = top - 1' in generated:
        missing.append('markLast = top - 1 (must be absent)')
    negative = sum(cpp_tokens(generated.replace(guard, '', 1)) != expected for guard in guards)
    passed = deterministic and matches_source and not missing and negative == len(guards)
    result = dict(event='prototype_ocr_codegen', passed=passed, deterministic=deterministic,
                  matches_source=matches_source, token_count=len(expected),
                  negative_controls=negative, missing_guards=missing,
                  generated_sha256=hashlib.sha256(generated.encode()).hexdigest(),
                  generator_sha256=hashlib.sha256((repo / 'tools/generate_ocr_port.py').read_bytes()).hexdigest(),
                  repeat_sha256=hashlib.sha256((repeat / 'cuda/prototype_ocr.cu').read_bytes()).hexdigest(),
                  repo_sources_written=False, windows_created=False, capture_used=False)
    (run / 'result.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    print(json.dumps(result))
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
