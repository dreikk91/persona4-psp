"""The scene lights of a PCSX2 savestate of Persona 4 (SLUS-217.82): the three RpLights K_Clump_GetLightA/B/C
(gp ba74/ba78/ba7c), their colours, directions and the world whose global-light list holds each, then every
world reachable from them with all its global lights.

usage: ps2_state_lights.py state.p2s
RpLight: +1 subtype (1 directional, 2 ambient), +2 flags (1 lights atomics), +4 frame, +0x18 colour,
+0x34 inWorld link. RpWorld: +0x3c directionalLightList (ambient and directional lights). RwFrame LTM at +0x50."""
import struct
import sys
import zipfile

mem = zipfile.ZipFile(sys.argv[1]).read('eeMemory.bin')


def u32(a):
    return struct.unpack_from('<I', mem, a & 0x1FFFFFF)[0]


def f32s(a, n):
    return struct.unpack_from('<%df' % n, mem, a & 0x1FFFFFF)


def light_line(light):
    sub, flags = mem[light + 1], mem[light + 2]
    colour = f32s(light + 0x18, 4)
    text = 'light %08x %s flags %d colour %.3f %.3f %.3f %.3f' % (
        light, {1: 'directional', 2: 'ambient'}.get(sub, 'type%d' % sub), flags, *colour)
    frame = u32(light + 4)
    if sub == 1 and frame:
        at = f32s(frame + 0x50 + 0x20, 3)
        text += ' at %.3f %.3f %.3f' % at
    return text


def world_of(light):
    """Walk the inWorld ring back to its list head: the head lives inside an RpWorld at +0x3c."""
    link = light + 0x34
    seen = set()
    node = u32(link)
    while node and node not in seen and node != link:
        seen.add(node)
        if mem[(node - 0x34) & 0x1FFFFFF] != 3:  # not a light: the list head
            return node - 0x3c
        node = u32(node)
    return None


def world_lights(world):
    head = world + 0x3c
    node, out = u32(head), []
    while node and node != head and len(out) < 16:
        out.append(node - 0x34)
        node = u32(node)
    return out


worlds = []
for name, gp in (('A', 0x764b64), ('B', 0x764b68), ('C', 0x764b6c)):
    light = u32(gp)
    if not light:
        print('light %s: none' % name)
        continue
    w = world_of(light)
    linked = u32(light + 0x34) != 0 and u32(u32(light + 0x34) + 4) == light + 0x34
    print('%s: %s; linked %d world %s' % (name, light_line(light), linked, '%08x' % w if w else '-'))
    if w and w not in worlds:
        worlds.append(w)
print('main world (gp ba70) %08x, main camera (gp ba80) %08x' % (u32(0x764b60), u32(0x764b70)))
for w in worlds:
    print('world %08x global lights:' % w)
    for light in world_lights(w):
        print('  ' + light_line(light))

# Every RpWorld (object type 7) in memory with a non-empty global-light list: field worlds carry their own lights.
print('all worlds with global lights:')
for a in range(0x100000, len(mem) - 0x80, 16):
    if mem[a] != 7 or mem[a + 1] != 0:
        continue
    head = a + 0x3c
    first = u32(head)
    if not (0x100000 <= first < 0x2000000) or first == head or u32(first + 4) != head:
        continue
    lights = world_lights(a)
    if not lights or any(mem[light & 0x1FFFFFF] != 3 for light in lights):  # not a light list: a false match
        continue
    print('world %08x' % a)
    for light in lights:
        print('  ' + light_line(light))
