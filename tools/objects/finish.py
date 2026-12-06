"""After check.py and export.py: crop <id>_ours.jpg, fold the check / export / brightness facts into record.json, and mirror the
review slots into the viewer's data/objects.json (only this object's record).

usage: python3.13 tools/objects/finish.py <id> [--field F]       (Pillow)
The crop box: objects.json's crop for <id>_orig.jpg when it gives one ('crop' / 'orig_crop' / 'crop_box': [x0, y0, x1, y1] in
1920 x 1080, with 'crop_field' / 'orig_field'), else the object's projected box in the field where it is largest."""
import json
import os
import shutil
import sys

from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402


def main():
    oid = sys.argv[1]
    d = C.obj_dir(oid)
    rec = C.load_record(oid)
    info = json.load(open(os.path.join(d, 'export.json')))
    chk = json.load(open(os.path.join(d, 'check.json')))
    lum_p = os.path.join(d, 'lum.json')
    lum = json.load(open(lum_p)) if os.path.exists(lum_p) else {}
    e = C.objects_entry(oid) or {}
    ip = info.get('inplace', {})
    crops = []      # (field, box, out name): objects.json's orig_crops, one _ours per _orig
    for c in e.get('orig_crops', []):
        f = str(int(c['field']))
        name = os.path.basename(c.get('img', 'img/%s_orig.jpg' % oid)).replace('_orig', '_ours')
        crops.append((f, [int(v) for v in c['crop_box_1920']], name))
    if not crops:
        f = max(ip, key=lambda k: (ip[k]['box'][2] - ip[k]['box'][0]) * (ip[k]['box'][3] - ip[k]['box'][1]))
        crops = [(f, ip[f]['box'], '%s_ours.jpg' % oid)]
    made = []
    for f, box, name in crops:
        if f not in ip:
            continue
        src = os.path.join(C.WT, ip[f]['render'])
        out = os.path.join(d, 'exports', name)
        Image.open(src).convert('RGB').crop(tuple(box)).save(out, quality=92)
        made.append(dict(field=int(f), box=box, img='img/' + name))
        if os.path.isdir(C.VIEWER_DATA):
            os.makedirs(os.path.join(C.VIEWER_DATA, 'img'), exist_ok=True)
            shutil.copy2(out, os.path.join(C.VIEWER_DATA, 'img', name))
    field, box = str(made[0]['field']), made[0]['box']
    rec['check'] = chk
    rec['export'] = info
    rec['brightness'] = lum
    rec['ours_crops'] = made
    rec['tris_new'] = info.get('glb', {}).get('tris')
    acc = rec.setdefault('acceptance', {})
    acc['geometry_check'] = 'pass' if chk['pass'] else 'fail'
    acc.setdefault('crop_comparison', 'pending review')
    acc.setdefault('reference_check', 'pending review')
    acc.setdefault('cold_review', 'pending')
    acc['status'] = 'pending review' if chk['pass'] else 'failing geometry check'
    C.save_record(oid, rec)
    slots = {'glb_new': 'glb/%s_new.glb' % oid, 'img_new_front': 'img/%s_new_front.jpg' % oid,
             'img_new_34': 'img/%s_new_34.jpg' % oid, 'img_ours': 'img/%s_ours.jpg' % oid,
             'ours_crops': made, 'tris_new': rec['tris_new'], 'references': rec.get('references', []), 'acceptance': acc}
    ok = C.update_objects_json(oid, slots)
    print('FINISH', oid, 'field', field, 'box', box, 'objects.json', 'updated' if ok else 'not found (record kept locally)')


if __name__ == '__main__':
    main()
