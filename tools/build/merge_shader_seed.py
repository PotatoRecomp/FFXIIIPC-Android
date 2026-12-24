"""Builds the shader seed (android/app/src/main/assets/ff13_seed.dxvk-cache) from DXVK state caches (version 10).

    merge_shader_seed.py scan  <white_data> <samplers.json>        samplers of every shader in the game data (3 minutes)
    merge_shader_seed.py merge <samplers.json> <out> <cache>...    one entry per pipeline
    merge_shader_seed.py stat  <samplers.json> <seed> <cache>...   what each cache would add

A cache of a player is in Logs shared from the launcher, or in Cache/Dxvk/app_process64.dxvk-cache on the phone.
Every phone's cache starts with a copy of the seed, so the current seed goes first, without a prefix: its entries are
skipped in the caches after it.

A prefix names the driver that recorded the entries. Without it, the tool keeps what it cannot decide:
    legacy:<cache>   ARM's driver, profile Stock-Mali-Legacy
    modern:<cache>   ARM's driver, profile Stock-Mali-Modern; and all caches of Beta 29 or later except legacy
    clip:<cache>     Adreno, Turnip, PanVK or PowerVR, app version before Beta 29

The rules are those of android/jni/dxvk_patches/ff13_pipeline_form.h, so an entry equals what the game asks for:
  - Blending off: the factors become the usual ones, the GPU ignores them.
  - Sampler types (constant 1): only the bits of samplers the pixel shader declares.
  - Binding mask: without the clip plane buffer, which the ARM drivers do not have. Its bit moved all later ones.
Drivers differ in one more point. FF13 sometimes binds a 2D texture where a shader declares a cube. Stock-Mali-Legacy
shaders look at the real type (constant 1). All others see the declared type only, and DXVK reports the slot as empty.
A pipeline with a bound cube is therefore stored twice, and the copy for the other drivers carries the mark 0xffffffff.
"""
import glob, hashlib, json, mmap, os, re, struct, sys, zlib
from concurrent.futures import ProcessPoolExecutor

HEADER = struct.pack('<4sII', b'DXVK', 10, 0)
BLEND_OFF = 0x003981CC      # SRC_ALPHA, ONE_MINUS_SRC_ALPHA, ADD for color and alpha, as DxvkOmAttachmentBlend packs them
SAMPLER_TYPE = 1            # D3D9SpecConstantId::SamplerType
NOT_USED = 0xFFFFFFFF       # SamplerTypesNotUsed
TYPE_BITS = {2: 0, 3: 2, 4: 1}  # D3DSAMPLER_TEXTURE_TYPE (2D, cube, volume) -> D3DRESOURCETYPE - D3DRTYPE_TEXTURE
FIELDS = (('format', 19), ('mask', 48), ('ia', 2), ('il', 2), ('rs', 4), ('ms', 4), ('ds', 2), ('om', 2), ('stencil', 8),
          ('swizzle', 8), ('blend', 32))


# ---- The cache file ----

def read_cache(path):
    """SHA-1 -> (stage mask, data), in file order. Stops the program on a damaged file."""
    raw = open(path, 'rb').read()
    if raw[:12] != HEADER:
        sys.exit(f'{path}: not a DXVK state cache of version 10')
    entries, pos = {}, 12
    while pos + 24 <= len(raw):
        head, = struct.unpack_from('<I', raw, pos)
        data, key = raw[pos + 24:pos + 24 + (head >> 8)], raw[pos + 4:pos + 24]
        if hashlib.sha1(data).digest() != key:
            sys.exit(f'{path}: damaged entry at byte {pos}')
        entries.setdefault(key, (head & 255, data))
        pos += 24 + (head >> 8)
    if pos != len(raw):
        sys.exit(f'{path}: {len(raw) - pos} bytes left at the end')
    return entries


def unpack(stages, data):
    if stages != 0x11:
        sys.exit(f'unexpected shader stages {stages:#x}')
    entry, pos = {'shaders': data[:48]}, 48
    for name, size in FIELDS:
        entry[name] = data[pos:pos + size]
        pos += size
    size = 4 * sum(entry['il'])
    entry['layout'] = data[pos:pos + size]
    pos += size
    used, = struct.unpack_from('<I', data, pos)
    ids = [i for i in range(12) if used >> i & 1]
    entry['constants'] = dict(zip(ids, struct.unpack_from(f'<{len(ids)}I', data, pos + 4)))
    if pos + 4 + 4 * len(ids) != len(data):
        sys.exit('unexpected entry size')
    return entry


def pack(entry):
    constants = {i: v for i, v in sorted(entry['constants'].items()) if v}
    return b''.join([entry['shaders'], *(entry[name] for name, _ in FIELDS), entry['layout'],
                     struct.pack(f'<I{len(constants)}I', sum(1 << i for i in constants), *constants.values())])


# ---- One entry per pipeline ----

def forms(entry, samplers, driver):
    """All entries to store for this one."""
    entry = dict(entry, constants=dict(entry['constants']))
    blend = struct.unpack('<8I', entry['blend'])
    entry['blend'] = struct.pack('<8I', *(b if b & 1 or i > 3 else b & 0x78000000 | BLEND_OFF for i, b in enumerate(blend)))

    types = entry['constants'].pop(SAMPLER_TYPE, 0)
    mask = int.from_bytes(entry['mask'], 'little')

    def make(mask, types):
        return dict(entry, mask=mask.to_bytes(48, 'little'), constants={**entry['constants'], SAMPLER_TYPE: types})

    in_vs, in_ps = (samplers.get(entry['shaders'][i:i + 20].hex()) for i in (4, 28))
    if in_vs is None or in_ps is None:
        return [make(mask, types)]

    # Vertex shader: constants, samplers, clip planes (or not). Pixel shader: constants, shared constants, samplers.
    clip = 1 + len(in_vs)
    first = clip + 2
    if driver == 'clip' or mask.bit_length() == first + len(in_ps) + 1:
        if not mask >> clip & 1:
            sys.exit('a clip plane buffer that is not bound: wrong driver prefix?')
        mask = mask & (1 << clip) - 1 | mask >> clip + 1 << clip
        driver = 'modern'
    if mask.bit_length() > first + len(in_ps):
        sys.exit('more bindings than the shaders have')
    if types == NOT_USED:
        return [make(mask, types)]

    types &= sum(3 << 2 * slot for slot, _ in in_ps)
    bit = {slot: 1 << first + i for i, (slot, _) in enumerate(in_ps)}
    special = {slot: TYPE_BITS[kind] for slot, kind in in_ps if TYPE_BITS[kind]}
    bound = [slot for slot in special if mask & bit[slot]]

    if types or driver == 'legacy' and bound:
        result = [make(mask, types)]
        for slot, kind in in_ps:
            if types >> 2 * slot & 3 != TYPE_BITS[kind]:
                mask &= ~bit[slot]
        return result + [make(mask, NOT_USED if any(mask & bit[slot] for slot in special) else 0)]
    if bound and driver == 'modern':
        result = [make(mask, NOT_USED)]
        if len(bound) == len(special):
            result.append(make(mask, sum(kind << 2 * slot for slot, kind in special.items())))
        return result
    return [make(mask, 0)]


def merge(samplers, paths):
    merged, seen, report = {}, {}, []
    for path in paths:
        driver, name = path.split(':', 1) if path.startswith(('legacy:', 'modern:', 'clip:')) else ('', path)
        # The same bytes from another kind of driver can be another pipeline.
        entries = {k: v for k, v in read_cache(name).items() if not seen.get(k, set()) & {'', driver}}
        for key in entries:
            seen.setdefault(key, set()).add(driver)
        before = len(merged)
        for stages, data in entries.values():
            for form in forms(unpack(stages, data), samplers, driver):
                merged.setdefault(pack(form), form['constants'][SAMPLER_TYPE])
        report.append((path, len(entries), len(merged) - before))

    # An entry without types is for all drivers and makes its marked copy needless.
    both = {pack(dict(e, constants={**e['constants'], SAMPLER_TYPE: NOT_USED}))
            for e in (unpack(0x11, data) for data, types in merged.items() if not types)}
    return {data: types for data, types in merged.items() if data not in both}, report


# ---- The game data ----

VERSION = re.compile(rb'\x00\x03[\xfe\xff]\xff')    # vs_3_0, ps_3_0


def shaders(blob):
    """(SHA-1, samplers) of every shader, samplers as (slot, D3DSAMPLER_TEXTURE_TYPE) in their order."""
    pos = 0
    while match := VERSION.search(blob, pos):
        start = match.start()
        pos, cur, count, samplers = start + 1, start + 4, 0, {}
        while cur + 4 <= len(blob) and count < 16384:
            token, = struct.unpack_from('<I', blob, cur)
            op, size = token & 0xFFFF, token >> 24 & 15
            if token == 0xFFFF:
                if count >= 2:
                    pos = cur + 4
                    yield hashlib.sha1(blob[start:pos]).hexdigest(), list(samplers.items())
                break
            if op == 0xFFFE:                        # comment
                cur += 4 + (token >> 16 & 0x7FFF) * 4
                continue
            if op > 0x60:
                break
            if op == 0x1F and size == 2 and cur + 12 <= len(blob):
                usage, register = struct.unpack_from('<II', blob, cur + 4)
                if (register >> 28 & 7 | register >> 8 & 0x18) == 10:
                    samplers[register & 0x7FF] = usage >> 27 & 15
            cur += 4 + size * 4
            count += 1


def scan_part(job):
    path, start, end = job
    found = {}
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        for pos in range(start, min(end, len(data) - 2), 2048):
            if data[pos:pos + 2] != b'\x78\xda':
                continue
            unzip, parts, cur = zlib.decompressobj(), [], pos
            try:
                while not unzip.eof and cur < min(pos + (4 << 20), len(data)):
                    parts.append(unzip.decompress(data[cur:cur + 65536]))
                    cur += 65536
            except zlib.error:
                continue
            found.update(shaders(b''.join(parts)))
    return found


def scan(root, out):
    files = [f'{root}/sys/white_imgu.win32.bin', f'{root}/sys/white_scru.win32.bin',
             *sorted(glob.glob(f'{glob.escape(root)}/zone/white_z*u_img*.win32.bin'))]
    found = dict(shaders(open(f'{root}/prog/win/bin/ffxiiiimg.exe', 'rb').read()))
    step = 64 << 20
    jobs = [(f, pos, pos + step) for f in files for pos in range(0, os.path.getsize(f), step)]
    with ProcessPoolExecutor(min(8, os.cpu_count() or 1)) as pool:
        for part in pool.map(scan_part, jobs):
            found.update(part)
    json.dump(found, open(out, 'w'))
    print(f'{len(files)} archives, {len(found)} shaders')


def main():
    if len(sys.argv) < 4 or sys.argv[1] not in ('scan', 'merge', 'stat'):
        sys.exit(__doc__)
    if sys.argv[1] == 'scan':
        return scan(sys.argv[2], sys.argv[3])
    samplers = json.load(open(sys.argv[2]))
    if sys.argv[1] == 'merge':
        out, paths = sys.argv[3], sys.argv[4:]
    else:
        out, paths = None, sys.argv[3:]
    merged, report = merge(samplers, paths)
    for path, count, new in report:
        print(f'{count:6} entries not in the files before, {new:6} added  {path[-90:]}')
    others = sum(v in (0, NOT_USED) for v in merged.values())
    legacy = sum(v != NOT_USED for v in merged.values())
    print(f'{len(merged)} entries: {others} for most drivers, {legacy} for Stock-Mali-Legacy')
    if out:
        with open(out, 'wb') as f:
            f.write(HEADER)
            for data in merged:
                f.write(struct.pack('<I', len(data) << 8 | 0x11) + hashlib.sha1(data).digest() + data)
        assert len(read_cache(out)) == len(merged)
        print(f'{out}: {os.path.getsize(out)} bytes')


if __name__ == '__main__':
    main()
