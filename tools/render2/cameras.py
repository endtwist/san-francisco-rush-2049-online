"""tools/render2/cameras.py -- the review cameras of the rebuilt stretch (tools/rebuild/common.py REVIEW_FRAMES: the game's dumped eye
and heading at fields 1150, 1600, 1750) in render2's world: glTF space (metres, y up, around the layout origin), as the Blender stills
(tools/rebuild/build.py review_cameras) frame them: eye, forward, world up +y, vertical field of view.

  python3 tools/render2/cameras.py OUT.json
"""
import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'rebuild'))
import common as C  # noqa: E402


def blender_to_gltf(v):
    return [v[0], v[2], -v[1]]


def main():
    layout = C.load_layout()
    space = C.Space(layout)
    cams = {}
    for name, frame in C.REVIEW_FRAMES.items():
        eye, fwd = C.camera_at(layout, frame)
        cams[name] = {'eye': blender_to_gltf(space.b(eye)), 'forward': blender_to_gltf(C.look_dir_blender(fwd)),
                      'fov_y_deg': C.CAMERA_FOV_Y, 'look_frame': frame}
    json.dump({'note': 'render2 review cameras (glTF space, metres); tools/render2/cameras.py', 'cameras': cams}, open(sys.argv[1], 'w'), indent=1)
    print(json.dumps(cams, indent=1))


main()
