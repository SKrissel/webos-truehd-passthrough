#!/usr/bin/env python3
"""Parser for GStreamer 1.x binary registry files (format "1.23.90", GStreamer 1.24),
written after gst/gstregistrybinary.c + gst/gstregistrychunks.c of GStreamer 1.24.10.
Read-only. Target: 32-bit little-endian (armhf): gulong/guint = 4 bytes, ALIGNMENT = 4.

usage:
  gstreg.py REG summary                 # header, counts, parse check up to EOF
  gstreg.py REG plugins                 # plugin list (name, file, size, mtime, features)
  gstreg.py REG features                # every feature: plugin, type, name, rank
  gstreg.py REG templates NAME...       # pad templates (with file offsets) of features NAME
  gstreg.py REG find TEXT               # all pad-template caps strings containing TEXT
"""
import struct
import sys

ALIGN = 4
MAGIC = b'\xc0\xde\xf0\x0d'


class ParseError(Exception):
    pass


class Reader:
    def __init__(self, data):
        self.d = data
        self.p = 0

    def align(self):
        if self.p % ALIGN:
            self.p += ALIGN - self.p % ALIGN

    def u32s(self, n):
        if self.p + 4 * n > len(self.d):
            raise ParseError('truncated struct at 0x%x' % self.p)
        v = struct.unpack_from('<%dI' % n, self.d, self.p)
        self.p += 4 * n
        return v

    def string(self):
        e = self.d.find(b'\0', self.p)
        if e < 0:
            raise ParseError('unterminated string at 0x%x' % self.p)
        off = self.p
        s = self.d[self.p:e]
        self.p = e + 1
        return off, s.decode('utf-8', 'replace')


def parse(data):
    if data[:4] != MAGIC:
        raise ParseError('bad magic')
    version = data[4:68].split(b'\0')[0].decode()
    r = Reader(data)
    r.p = 68
    r.align()
    (env_hash,) = r.u32s(1)
    plugins = []
    while r.p + 16 < len(data):  # same loop condition as read_cache (sizeof PluginElement = 16)
        r.align()
        start = r.p
        file_size, file_mtime, n_deps, nfeatures = r.u32s(4)
        names = ['name', 'description', 'filename', 'version', 'license', 'source',
                 'package', 'origin', 'release_datetime', 'status', 'cache']
        pl = {'offset': start, 'file_size': file_size, 'file_mtime': file_mtime,
              'n_deps': n_deps, 'features': []}
        for k in names:
            pl[k] = r.string()[1]
        for _ in range(nfeatures):
            _, type_name = r.string()
            _, fname = r.string()
            ft = {'type': type_name, 'name': fname, 'templates': []}
            if type_name == 'GstElementFactory':
                r.align()
                rank, npad, nif, nuri = r.u32s(4)
                ft['rank'] = rank
                ft['metadata'] = r.string()[1]
                for _ in range(npad):
                    r.align()
                    direction, presence = r.u32s(2)
                    name_off, tname = r.string()
                    caps_off, caps = r.string()
                    ft['templates'].append({'direction': direction, 'presence': presence,
                                            'name': tname, 'caps': caps, 'caps_offset': caps_off})
                if nuri:
                    r.align()
                    r.u32s(1)  # uri_type (gstregistrychunks.c: *in += sizeof (factory->uri_type))
                    for _ in range(nuri):
                        r.string()
                for _ in range(nif):
                    r.string()
            elif type_name == 'GstTypeFindFactory':
                r.align()
                rank, next_ = r.u32s(2)
                ft['rank'] = rank
                r.string()
                for _ in range(next_):
                    r.string()
            elif type_name == 'GstDeviceProviderFactory':
                r.align()
                (ft['rank'],) = r.u32s(1)
                r.string()
            elif type_name == 'GstTracerFactory':
                r.align()
                (ft['rank'],) = r.u32s(1)
            elif type_name == 'GstDynamicTypeFactory':
                r.align()
                ft['rank'], _ = r.u32s(2)
            else:
                raise ParseError('unknown feature type %r at 0x%x' % (type_name, r.p))
            pl['features'].append(ft)
        for _ in range(n_deps):
            r.align()
            flags, n_env, n_paths, n_names, eh, sh = r.u32s(6)
            for _ in range(n_names + n_paths + n_env):
                r.string()
        pl['end'] = r.p
        plugins.append(pl)
    return {'version': version, 'env_hash': env_hash, 'plugins': plugins, 'end': r.p, 'size': len(data)}


def main():
    data = open(sys.argv[1], 'rb').read()
    cmd = sys.argv[2] if len(sys.argv) > 2 else 'summary'
    reg = parse(data)
    pls = reg['plugins']
    if cmd == 'summary':
        nfeat = sum(len(p['features']) for p in pls)
        print('version %s, filter_env_hash 0x%08x, %d plugins, %d features' % (reg['version'], reg['env_hash'], len(pls), nfeat))
        print('parsed up to 0x%x of 0x%x bytes (remaining %d, must be < 16)' % (reg['end'], reg['size'], reg['size'] - reg['end']))
    elif cmd == 'plugins':
        for p in pls:
            print('%-28s size=%-8d mtime=%-10d feats=%-3d %s' % (p['name'], p['file_size'], p['file_mtime'], len(p['features']), p['filename']))
    elif cmd == 'features':
        for p in pls:
            for f in p['features']:
                print('%s\t%s\t%s\t%s' % (p['name'], f['type'], f['name'], f.get('rank')))
    elif cmd == 'templates':
        want = set(sys.argv[3:])
        for p in pls:
            for f in p['features']:
                if f['name'] in want:
                    print('== %s (plugin %s, %s, rank %s)' % (f['name'], p['name'], p['filename'], f.get('rank')))
                    for t in f['templates']:
                        print('  %s dir=%d pres=%d caps@0x%x len=%d: %s' % (t['name'], t['direction'], t['presence'], t['caps_offset'], len(t['caps']), t['caps']))
    elif cmd == 'find':
        for p in pls:
            for f in p['features']:
                for t in f['templates']:
                    if sys.argv[3] in t['caps']:
                        print('%s/%s/%s caps@0x%x' % (p['name'], f['name'], t['name'], t['caps_offset']))


if __name__ == '__main__':
    main()
