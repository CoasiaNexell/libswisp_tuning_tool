# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 CoAsia Nexell Co., Ltd.
"""ISP settings (a variant) <-> nexell_swisp overrides YAML.

variant = {dotted key: value} (e.g. {'isp_config.luma_nr.strength': 0.5, 'isp_config.luma_nr.radius': 1}).
The empty variant {} = shipped defaults (installed profiles + usage, no overrides).
Nexell SW ISP 0.10: every panel key is an isp_config key; there is no tuning section.
(the part of nexell_isp_iqv_validation/swisp_tune/space.py that live tuning needs)
"""
import hashlib
import json
import os
import subprocess
import tempfile

import yaml

from . import CONFIG

from . import ROOT

# Writes the shipped defaults in readIspConfig() form (native/defaults.cpp). SW ISP
# 0.10 installs its profiles sealed (cns/module.bin), so they are asked of the library.
def _defaults_tool():
    if os.environ.get('SWISP_LIVE_DEFAULTS'):
        return os.environ['SWISP_LIVE_DEFAULTS']
    for sub in ('bin', 'build'):   # the installed package, the repository build
        p = os.path.join(ROOT, sub, 'swisp_live_defaults')
        if os.access(p, os.X_OK):
            return p
    return os.path.join(ROOT, 'build', 'swisp_live_defaults')


DEFAULTS_TOOL = _defaults_tool()
_DEFAULTS = None


def _norm(v):
    if isinstance(v, bool):
        return 'on' if v else 'off'
    if isinstance(v, float):
        v = float(f'{v:.6g}')   # writeIspConfig() writes floats at full precision (0.18000000715)
    if isinstance(v, float) and v.is_integer():
        return int(v) if abs(v) < 1e9 else v
    return v


def _read_cv_yaml(p):
    with open(p) as f:
        txt = '\n'.join(l for l in f.read().splitlines() if not l.startswith('%YAML') and l.strip() != '---')
    return yaml.safe_load(txt) or {}


def _library_config(*opts, extra=()):
    """swisp_live_defaults [opts] [extra args] -> the isp_config a session opens with, dotted."""
    flat = {}

    def walk(prefix, d):
        for k, v in d.items():
            if isinstance(v, dict):
                walk(f'{prefix}{k}.', v)
            elif not isinstance(v, list):
                flat[prefix + k] = _norm(v)
    with tempfile.TemporaryDirectory() as td:
        out = os.path.join(td, 'config.yaml')
        args = []
        for o in opts:
            if o == 'no-usage':   # an empty usage profile: the module's layer alone
                empty = os.path.join(td, 'empty_usage.yaml')
                with open(empty, 'w') as f:
                    f.write('%YAML:1.0\n---\nversion: 1\n')
                args += ['--usage', empty]
        r = subprocess.run([DEFAULTS_TOOL, out] + args + list(extra), capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(f'{DEFAULTS_TOOL} failed: {r.stderr.strip()}')
        d = _read_cv_yaml(out)
    walk('isp_config.', d.get('isp_config') or {})
    return flat


def shipped_defaults():
    """Shipped isp_config (installed profiles + the module's usage profile, no overrides), dotted."""
    global _DEFAULTS
    if _DEFAULTS is None:
        _DEFAULTS = _library_config()
    return _DEFAULTS


_MODULE = None


def module_defaults():
    """The installed module's isp_config without its usage profile, dotted: what a
    usage profile of one's own is read over (it takes the shipped one's place)."""
    global _MODULE
    if _MODULE is None:
        _MODULE = _library_config('no-usage')
    return _MODULE


FILE_KINDS = ('overrides', 'usage', 'isp-config')


def file_kind(path):
    """What an exported (or hand-written) config file is, from its form and name:
    no top-level `version:` = readIspConfig() form; `*_usage.yaml` or a usage
    header = a usage profile; otherwise an overrides file."""
    with open(path) as f:
        text = f.read()
    lines = text.splitlines()
    if not any(l.startswith('version:') for l in lines):
        return 'isp-config'
    if path.endswith('_usage.yaml') or any(l.startswith('# Usage profile') for l in lines):
        return 'usage'
    return 'overrides'


def load_file(path, kind='auto'):
    """A config file -> the variant (panel values that differ from shipped) a
    session opened with it would have, read by the library as an application
    reads it: overrides over the shipped layers, a usage profile in the shipped
    one's place, an isp_config file through readIspConfig() over the shipped config."""
    if kind == 'auto':
        kind = file_kind(path)
    if kind not in FILE_KINDS:
        raise ValueError(f'kind must be one of {", ".join(FILE_KINDS)}')
    flat = _library_config(extra=('--' + kind, path))
    return kind, normalize(flat)


def usage_variant(variant):
    """Variant -> the keys a usage profile must hold to give it. A usage profile
    replaces the shipped one (view_low_light), so it carries every key the shipped
    one sets, with the variant's changes over them: each key where shipped +
    variant differs from the module alone."""
    final = {**shipped_defaults(), **normalize(variant)}
    module = module_defaults()
    return {k: x for k, x in sorted(final.items()) if module.get(k, object()) != x}


def normalize(variant):
    """Drops keys equal to the shipped values: the same settings give the same id."""
    dflt = shipped_defaults()
    return {k: _norm(v) for k, v in sorted(variant.items()) if dflt.get(k, object()) != _norm(v)}


def variant_id(variant):
    v = normalize(variant)
    if not v:
        return 'base'
    return 'v' + hashlib.sha1(json.dumps(v, sort_keys=True).encode()).hexdigest()[:10]


def nest(variant):
    root = {}
    for k, v in sorted(variant.items()):
        parts = k.split('.')
        d = root
        for p in parts[:-1]:
            d = d.setdefault(p, {})
        d[parts[-1]] = v
    return root


def _scalar(v):
    if isinstance(v, bool):
        return 'on' if v else 'off'
    if isinstance(v, float):
        return f'{v:g}'
    if isinstance(v, int):
        return str(v)
    s = str(v)
    if s in ('on', 'off', 'srgb', 'gamma', 'natural', 'crisp', 'average', 'center', 'sensor') or s.isidentifier():
        return s
    return json.dumps(s)


def _emit(d, ind, lines):
    for k, v in d.items():
        if isinstance(v, dict):
            lines.append(f"{' ' * ind}{k}:")
            _emit(v, ind + 3, lines)
        else:
            lines.append(f"{' ' * ind}{k}: {_scalar(v)}")


def overrides_text(variant, header=None, kind='overrides', root_only=None):
    """YAML that OpenCV FileStorage reads (the form of isp_defaults.yaml).
    root_only='isp_config': for readIspConfig() -- the isp_config root only, no version key."""
    lines = ['%YAML:1.0', '---']
    if header:
        lines += ['# ' + h for h in header.splitlines()]
    if not root_only:
        lines.append('version: 1')
    tree = nest(variant)
    for sec in ((root_only,) if root_only else ('isp_config',)):
        if sec in tree:
            lines.append(f'{sec}:')
            _emit(tree[sec], 3, lines)
    if kind == 'overrides' and not tree:
        lines.append('# no keys changed: the shipped defaults')
    return '\n'.join(lines) + '\n'


def write_overrides(variant, path, header=None, kind='overrides', root_only=None):
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, 'w') as f:
        f.write(overrides_text(variant, header, kind, root_only))
    return path


def isp_params():
    """The GUI ISP panel items (config/isp_params.yaml) + shipped defaults."""
    with open(os.path.join(CONFIG, 'isp_params.yaml')) as f:
        doc = yaml.safe_load(f)
    dflt = shipped_defaults()
    for sec in doc['sections']:
        for p in sec['params']:
            p['default'] = dflt.get(p['key'])
            if p['type'] == 'enum':
                p['options'] = [_norm(o) if not isinstance(o, bool) else ('on' if o else 'off') for o in p['options']]
    return doc['sections']


def parse_variant(text):
    """JSON variant from the GUI -> normalized variant (keys equal to shipped values dropped)."""
    v = json.loads(text) if text else {}
    if not isinstance(v, dict):
        raise ValueError('variant JSON must be an object')
    return normalize(v)


def describe(variant, ascii=False):
    if not variant:
        return 'shipped defaults'
    return ', '.join(f"{k.replace('isp_config.', '')}={v}"
                     for k, v in sorted(variant.items()))
