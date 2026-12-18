import glob, os
from PIL import Image, ImageDraw
files = sorted(glob.glob('out/*.ppm'))
COLS, PER = 3, 12
S = 2
for n in range(0, len(files), PER):
    chunk = files[n:n + PER]
    rows = (len(chunk) + COLS - 1) // COLS
    sheet = Image.new('RGB', (COLS * (320 * S + 12), rows * (172 * S + 26)), (40, 44, 52))
    d = ImageDraw.Draw(sheet)
    for i, f in enumerate(chunk):
        im = Image.open(f).resize((320 * S, 172 * S), Image.NEAREST)
        x = (i % COLS) * (320 * S + 12) + 6
        y = (i // COLS) * (172 * S + 26) + 20
        sheet.paste(im, (x, y))
        d.text((x, y - 16), os.path.basename(f)[:-4], fill=(255, 255, 255))
    sheet.save('out/sheet_%02d.png' % (n // PER))
print(len(files), 'shots')
