"""Writes the fixture of test_repaint.sh into argv[1]: models/CAR3FRAME1@paint.glb (one triangle, a repaintable material),
its texture and paint map, an empty CAR3SHEEN@paint.glb and a per-paint CAR3FRAME1@paint5-1-1.glb, with car_models.write_glb."""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
import numpy as np
from PIL import Image
import car_models

out = os.path.join(sys.argv[1], 'models')
os.makedirs(os.path.join(out, 'textures', 'CAR3'), exist_ok=True)
fixed = np.zeros((1, 4, 4), np.uint8)
fixed[..., 3] = 255
fixed[0, 3, :3] = [10, 20, 30]                          # texel 3: fixed detail only
weights = np.zeros((1, 4, 3), np.uint8)
weights[0, 0] = [255, 0, 0]                             # texel 0: primary
weights[0, 1] = [0, 128, 0]                             # texel 1: half the second colour
weights[0, 2] = [0, 0, 255]                             # texel 2: third
Image.fromarray(fixed, 'RGBA').save(os.path.join(out, 'textures', 'CAR3', 'BODY.png'))
Image.fromarray(weights, 'RGB').save(os.path.join(out, 'textures', 'CAR3', 'BODY.paint.png'))
tri = (np.array([[0, 0, 0], [16, 0, 0], [0, 16, 0]], float), np.array([[0, 0], [1, 0], [0, 1]], float), np.ones((3, 4)), 0)
normals = car_models.smooth_normals([tri])
uri = lambda n: 'textures/CAR3/%s.png' % n
car_models.write_glb(os.path.join(out, 'CAR3FRAME1@paint.glb'), [tri], normals, ['BODY'], uri, set(), lambda n: 'textures/CAR3/BODY.paint.png')
car_models.write_glb(os.path.join(out, 'CAR3FRAME1@paint5-1-1.glb'), [tri], normals, ['BODY'], uri, set())
car_models.write_glb(os.path.join(out, 'CAR3SHEEN@paint.glb'), [], [], [], uri, set())
