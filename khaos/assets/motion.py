"""Saves the movements in a Blender file for `khaos.Clip`. Works with Blender 4.5.

    blender -b --disable-autoexec body.blend --python-exit-code 1 -P motion.py -- OUTPUT_FOLDER

Every action becomes ACTION.motion, played by the first armature. The model faces +Y in Blender, which is -Z in Khaos.
The first bone moves and turns; all others only turn, unless the armature has a property "free" of 1. Bones go in the order of their number property "bone", or as
they are listed. An action can have two properties: "travel", the metres that one round covers, and "loops" (1 or 0).
A round's last frame is left out when it loops, because it is the first one again.
"""
import bpy, os, struct, sys
from mathutils import Matrix

TO_ENGINE = Matrix(((1, 0, 0), (0, 0, 1), (0, -1, 0)))


def bones_of(rig):
    bones = [b for _, b in sorted(enumerate(rig.data.bones), key=lambda e: (e[1].get('bone', e[0]), e[0]))]
    for i, b in enumerate(bones):
        if b.parent and bones.index(b.parent) >= i: raise SystemExit(b.name + ' comes before its parent')
        if not b.parent and i: raise SystemExit(b.name + ' has no parent, and only the first bone may have none')
    return bones


def save(rig, action, path):
    scene = bpy.context.scene
    bones = bones_of(rig)
    rig.animation_data_create().action = action
    if action.slots: rig.animation_data.action_slot = action.slots[0]
    first, last = (int(round(f)) for f in action.frame_range)
    loops, free = int(action.get('loops', 1)), int(rig.get('free', 0))
    count = last - first + (0 if loops else 1)
    rate = scene.render.fps / scene.render.fps_base
    out = bytearray(struct.pack('<4sIIffI', b'KMO1', len(bones), count, (last - first) / rate, action.get('travel', 0.0), loops + 2 * free))
    for f in range(first, first + count):
        scene.frame_set(f)
        # How each bone has turned since the rest pose.
        turned = {b.name: rig.pose.bones[b.name].matrix @ b.matrix_local.inverted() for b in bones}
        for b in bones if free else bones[:1]:
            at = rig.pose.bones[b.name].matrix.translation
            if b.parent: at = turned[b.parent.name].inverted() @ at
            out += struct.pack('<3f', *(TO_ENGINE @ (at - b.matrix_local.translation)))
        for b in bones:
            m = turned[b.name].to_3x3()
            if b.parent: m = turned[b.parent.name].to_3x3().inverted() @ m
            q = (TO_ENGINE @ m @ TO_ENGINE.transposed()).to_quaternion().normalized()
            out += struct.pack('<4h', *(int(round(v * 32767)) for v in (q.x, q.y, q.z, q.w)))
    with open(path, 'wb') as file: file.write(out)
    print('saved', os.path.basename(path), count, 'frames', len(out), 'bytes')


if __name__ == '__main__':
    folder = sys.argv[sys.argv.index('--') + 1]
    rig = next(o for o in bpy.data.objects if o.type == 'ARMATURE')
    for action in bpy.data.actions: save(rig, action, os.path.join(folder, action.name + '.motion'))
