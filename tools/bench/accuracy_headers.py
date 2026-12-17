"""Spreadsheet headers and station labels with matched horizontal controls."""
from dataclasses import replace
from PIL import Image, ImageDraw

from accuracy_interfaces import Scene, face


def label(scene, row, centre, text, fnt, colour, degrees):
    # Transform the glyph alpha only. Grid lines and bars never enter the mask.
    left, top, right, bottom = fnt.getbbox(text)
    mask = Image.new('L', (right - left + 8, bottom - top + 8))
    ImageDraw.Draw(mask).text((4 - left, 4 - top), text, font=fnt, fill=255)
    mask = mask.rotate(degrees, resample=Image.Resampling.BICUBIC, expand=True)
    mask = mask.crop(mask.getbbox())
    x, y = centre[0] - mask.width // 2, centre[1] - mask.height // 2
    box = (x, y, x + mask.width, y + mask.height)
    if min(x, y, scene.image.width - box[2], scene.image.height - box[3]) < 3 or scene.mask.crop(box).getbbox():
        raise ValueError(f'Clipped or overlapping label in {scene.name}')
    scene.image.paste(colour, box, mask)
    scene.mask.paste(mask, box)
    scene.lines.setdefault(row, []).append(text)
    scene.boxes.append(box)


def rotated_headers():
    for variant, degrees in [('level', 0), ('slanted', 68), ('upright', 90)]:
        scene = Scene('holdout_stock_' + variant, 'stock_columns_' + variant,
                      (600, 328), '#ffffff')
        draw = ImageDraw.Draw(scene.image)
        draw.rectangle((20, 16, 580, 54), fill='#1f634e')
        scene.put(0, (35, 35), 'Depot inventory', face('segoeuib.ttf', 18),
                  'white', anchor='lm')
        draw.rectangle((20, 54, 580, 186), fill='#e0f2eb')
        draw.rectangle((20, 226, 580, 266), fill='#f0f6f4')
        for x in range(20, 581, 112):
            draw.line((x, 54, x, 306), fill='#aabfb7')
        for y in range(186, 307, 40):
            draw.line((20, y, 580, y), fill='#aabfb7')
        columns = [('Warehouse', 'East', 'West', 'South'), ('Received', '237', '385', '124'),
                   ('Dispatched', '198', '300', '117'), ('Damaged', '12', '6', '2'),
                   ('Remaining', '27', '79', '5')]
        for i, (title, *values) in enumerate(columns):
            x = 76 + i * 112
            label(scene, 1, (x, 120), title, face('segoeuib.ttf', 16), '#11372b', degrees)
            for j, value in enumerate(values):
                scene.put(j + 2, (x, 206 + j * 40), value, face('segoeui.ttf', 14),
                          '#242d33', anchor='mm')
        yield replace(scene.case(), panels=tuple(c[0] for c in columns) if degrees else ())

    for variant, degrees in [('level', 0), ('slanted', -61), ('vertical', -90)]:
        scene = Scene('holdout_rain_' + variant, 'rain_axis_' + variant,
                      (640, 392), '#161d2c')
        draw = ImageDraw.Draw(scene.image)
        scene.put(0, (24, 26), 'Rainfall by station', face('segoeuib.ttf', 19),
                  '#fafcff', anchor='lm')
        label(scene, 1, (52, 151), 'Depth (mm)', face('segoeui.ttf', 14),
              '#d9e6f2', 90 if degrees else 0)
        for i in range(5):
            y = 60 + i * 46
            draw.line((128, y, 608, y), fill='#44546a')
            scene.put(i + 2, (118, y), str(80 - i * 20), face('segoeui.ttf', 13),
                      '#c3d1e4', anchor='rm')
        stations = [('Glenview', 38), ('Alder Hill', 71), ('Fairbank', 50),
                    ('North Quay', 64), ('Redwood', 28)]
        for i, (name, depth) in enumerate(stations):
            x = 176 + 96 * i
            draw.rectangle((x - 25, 244 - round(depth * 2.3), x + 25, 243), fill='#55c2e5')
            label(scene, 7, (x, 298), name, face('segoeui.ttf', 13), '#f2f7ff', degrees)
        draw.rectangle((238, 359, 250, 371), fill='#55c2e5')
        scene.put(8, (260, 365), 'March totals', face('segoeui.ttf', 14),
                  '#eef6ff', anchor='lm')
        titles = ('Depth (mm)', *(name for name, _ in stations))
        yield replace(scene.case(), panels=titles if degrees else ())
