#!/usr/bin/env python3
"""Creates app/files: the plugin, its settings, our registry entry and the patch recipe for the TV.

  python3 tools/make_files.py

Needs plugin/build/arm/libgsttruehdmat.so (plugin/build.sh) and the TV's original files in tv-files/
(copy them from the TV, see README.md). No LG file ends up in app/files: the recipe only holds offsets with
the few old and new bytes, checksums, and our own registry entry for the plugin.
"""
import hashlib, os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import gstreg

NAME = 'LG G4 (o24), webOS 11.2.0'
RECIPE = 'o24-webos-11.2.0.conf'
DATA = '/home/root/truehd'                 # where the app keeps the plugin on the TV; part of the registry entry
TV_FILES = os.environ.get('TV_FILES', os.path.join(TOP, 'tv-files'))
PLUGIN_SO = os.path.join(TOP, 'plugin', 'build', 'arm', 'libgsttruehdmat.so')
OUT = os.path.join(TOP, 'app', 'files')

DTS_CAPS = b'audio/x-private1-dts'         # 20 bytes; LG's DTS decoder path is reused for TrueHD
TRUEHD_CAPS = b'audio/x-truehd      '      # 20 bytes, spaces instead of NUL (registry strings have no length)

# key: (file name in tv-files, path on the TV, SHA-256 of the original, [(offset, old, new, why)])
FILES = {
    'LGAUDIODEC': ('libgstlgaudiodec.so', '/usr/lib/gstreamer-1.0/libgstlgaudiodec.so',
        '9f562514c7b87120b6ccae05f2955a0dee40f4287a7824c11ab5a6afc302cc16', [
        (0x2c671, DTS_CAPS, TRUEHD_CAPS, 'DTS sink pad template accepts audio/x-truehd'),
        (0x2b3d0, b'x-private1-dts\0', b'x-truehd' + b'\0' * 7, 'mime map entry 27 matches x-truehd'),
        (0x22c0c, bytes.fromhex('0b22'), bytes.fromhex('1622'), 'codec for the DSP: 11 (DTS) -> 22 (MAT)'),
        (0x22c0e, bytes.fromhex('0a23'), bytes.fromhex('0923'), 'input format 10 -> 9 (raw feed)'),
        (0x0ed06, bytes.fromhex('3800'), bytes.fromhex('cc01'), 'codec 22 takes the raw-feed branch of select_codec'),
    ]),
    'DECPROXY': ('libgstdecproxy.so', '/usr/lib/gstreamer-1.0/libgstdecproxy.so',
        '4d21b8f6c22042a7b6a167ddc7deb50426ed430d98b4d03e03e89f4aff569974', [
        (0xc842, DTS_CAPS, TRUEHD_CAPS, 'decoder proxy sink template accepts audio/x-truehd'),
    ]),
    'FAKEDEC': ('libgstfakedec.so', '/usr/lib/gstreamer-1.0/libgstfakedec.so',
        '332cfe4a225e8cd36c6ad864339c5484995d4aa932817ddd253818a2c0d9300d', [
        (0x4580, DTS_CAPS, TRUEHD_CAPS, 'fake audio decoder sink template accepts audio/x-truehd'),
    ]),
    # decodebin3 sort_streams() moves tracks with the default flag (GST_STREAM_FLAG_SELECT) to the front, but
    # Jellyfin counts tracks in file order and then selects the wrong one. Without these two jumps only the
    # stream id decides, i.e. the file order. Side effect: apps that select no track start with the first one.
    'PLAYBACK': ('libgstplayback.so', '/usr/lib/gstreamer-1.0/libgstplayback.so',
        '15587fc26ee568b5f54a22505644aa510c2cfdfcabce1985ad81901d7de3d31e', [
        (0x16f3c, bytes.fromhex('51d4'), bytes.fromhex('00bf'), 'sort_streams: default track first -> nop (a)'),
        (0x16f40, bytes.fromhex('7ad4'), bytes.fromhex('00bf'), 'sort_streams: default track first -> nop (b)'),
    ]),
    'REGISTRY': ('gst_1_0_registry.arm.bin', '/mnt/lg/flash/data/gst_1_0_registry.arm.bin',
        'bc6decfea978e289ed47690922ed6a750d68bc9038e1699f86521ee5510ca012', [
        (0x20d52, DTS_CAPS, TRUEHD_CAPS, 'registry: sink caps of dts_audiodec'),
        (0x6a70e, DTS_CAPS, TRUEHD_CAPS, 'registry: sink caps of decproxy'),
        (0x6b964, DTS_CAPS, TRUEHD_CAPS, 'registry: sink caps of fakeadec'),
    ]),
}
OPTIONS = {'PLAYBACK': 'tracks'}           # mounted only while the option is switched on in the app

# Registry entry of the plugin; must match GST_PLUGIN_DEFINE and class_init in plugin/src/gsttruehdmat.c
PLUGIN = dict(
    desc=[  # order as in gstregistrychunks.c (load_plugin)
        ('name', 'truehdmat'),
        ('description', 'TrueHD to MAT frame packer'),
        ('filename', DATA + '/libgsttruehdmat.so'),
        ('version', '1.24.10'),
        ('license', 'LGPL'),
        ('source', 'truehdmat'),
        ('package', 'TrueHD Passthrough'),
        ('origin', 'https://github.com/SKrissel/webos-truehd-passthrough'),
        ('release_datetime', ''),
        ('status', ''),
        ('cache', ''),
    ],
    feature='truehdmatpack',
    rank=257,                                 # GST_RANK_PRIMARY + 1, before dts_audiodec (128)
    metadata='metadata, long-name=(string)"TrueHD\\ MAT\\ packer", klass=(string)Codec/Parser/Audio, '
             'description=(string)"Packs\\ Dolby\\ TrueHD\\ access\\ units\\ into\\ MAT\\ frames\\ '
             '\\(IEC\\ 61937-9\\)", author=(string)"TrueHD\\ Passthrough";',
    templates=[  # (direction 1=src 2=sink, presence 0=always, name, caps)
        (1, 0, 'src', 'audio/x-truehd, framed=(boolean)true, alignment=(string){ mat, au }; '
                      'audio/x-true-hd, framed=(boolean)true, alignment=(string){ mat, au }'),
        (2, 0, 'sink', 'audio/x-true-hd'),
    ],
)


def sha(b):
    return hashlib.sha256(b).hexdigest()


def plugin_chunk(start, so_size, so_mtime):
    """Plugin entry in the format of gstregistrychunks.c (32 bit, ALIGNMENT 4), appended at offset start."""
    out = bytearray()

    def align():
        while (start + len(out)) % 4:
            out.append(0)

    def u32(*v):
        out.extend(struct.pack('<%dI' % len(v), *v))

    def s(x):
        out.extend(x.encode() + b'\0')

    align()
    u32(so_size, so_mtime, 0, 1)                     # file_size, file_mtime, n_deps, n_features
    for _, val in PLUGIN['desc']:
        s(val)
    s('GstElementFactory')
    s(PLUGIN['feature'])
    align()
    u32(PLUGIN['rank'], len(PLUGIN['templates']), 0, 0)   # rank, n_padtemplates, n_interfaces, n_uriprotocols
    s(PLUGIN['metadata'])
    for direction, presence, name, caps in PLUGIN['templates']:
        align()
        u32(direction, presence)
        s(name)
        s(caps)
    return bytes(out)


def main():
    so = open(PLUGIN_SO, 'rb').read()
    for field in (b'TrueHD Passthrough', PLUGIN['desc'][7][1].encode(), b'TrueHD to MAT frame packer'):
        assert field in so, 'the registry entry does not match the plugin: %r' % field
    mtime = int(os.stat(PLUGIN_SO).st_mtime)
    lines = ['# made by tools/make_files.py', 'NAME ' + NAME, 'PLUGIN %s %d' % (sha(so), mtime),
             '# OPTION KEY NAME: the file is only mounted while NAME is switched on (file DATA/NAME-off absent)']
    lines += ['OPTION %s %s' % kv for kv in OPTIONS.items()]
    for key, (name, target, want, patches) in FILES.items():
        orig = open(os.path.join(TV_FILES, name), 'rb').read()
        assert sha(orig) == want, '%s is not the known original (%s)' % (name, NAME)
        new = bytearray(orig)
        body = []
        for off, old, repl, why in patches:
            assert bytes(new[off:off + len(old)]) == old and len(old) == len(repl), (name, hex(off))
            new[off:off + len(old)] = repl
            body.append('PATCH %s %d %s %s' % (key, off, old.hex(), repl.hex()))
        if key == 'REGISTRY':
            chunk = plugin_chunk(len(new), len(so), mtime)
            new += chunk
            with open(os.path.join(OUT, 'registry-entry.bin'), 'wb') as f:
                f.write(chunk)
            body.append('APPEND REGISTRY registry-entry.bin')
            a, b = gstreg.parse(orig)['plugins'], gstreg.parse(bytes(new))['plugins']
            assert len(b) == len(a) + 1 and b[-1]['filename'] == DATA + '/libgsttruehdmat.so'
        lines += ['FILE %s %s %s %s' % (key, target, want, sha(new))] + body
    os.makedirs(os.path.join(OUT, 'recipes'), exist_ok=True)
    with open(os.path.join(OUT, 'recipes', RECIPE), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    with open(os.path.join(OUT, 'libgsttruehdmat.so'), 'wb') as f:
        f.write(so)
    with open(os.path.join(TOP, 'plugin', 'truehdmat.conf')) as src, open(os.path.join(OUT, 'truehdmat.conf'), 'w') as f:
        f.write(src.read())
    print('app/files ok, plugin', sha(so)[:16])


if __name__ == '__main__':
    main()
