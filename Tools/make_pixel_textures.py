# Makes the pixel look's textures (Godot/pixel_look.gd) from the game's photo textures: each photo shrunk to a few dozen
# pixels a side (it repeats without a seam, so the small one does too), its light and dark pulled apart again (shrinking
# averages them away), then snapped to a handful of colours. Plain PNGs in Godot/textures_pixel/<group>/<name>.png: open
# and redraw any of them in a pixel editor, the game takes whatever is there.
#   python Tools/make_pixel_textures.py [pixels a side, 64] [colours, 6]
import glob, os, sys
from PIL import Image, ImageEnhance

ROOT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'Godot')
SIDE = int(sys.argv[1]) if len(sys.argv) > 1 else 64
COLOURS = int(sys.argv[2]) if len(sys.argv) > 2 else 6

made = 0
for photo in sorted(glob.glob(os.path.join(ROOT, 'textures', '*', '*_color.jpg'))):
    group = os.path.basename(os.path.dirname(photo))
    name = os.path.basename(photo)[:-len('_color.jpg')]
    image = Image.open(photo).convert('RGB')
    wide = SIDE
    high = max(8, SIDE * image.size[1] // image.size[0])
    small = image.resize((wide, high), Image.BOX)
    small = ImageEnhance.Contrast(small).enhance(2.2)
    small = small.quantize(colors=COLOURS, method=Image.MEDIANCUT, dither=Image.Dither.NONE).convert('RGB')
    folder = os.path.join(ROOT, 'textures_pixel', group)
    os.makedirs(folder, exist_ok=True)
    small.save(os.path.join(folder, name + '.png'))
    made += 1
    print('%s/%s: %d x %d, %d colours' % (group, name, wide, high, COLOURS))
print('%d textures in %s' % (made, os.path.join(ROOT, 'textures_pixel')))
