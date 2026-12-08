# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 CoAsia Nexell Co., Ltd.
"""python3 -m swisp_live state | write-overrides | export | load  (run by the GUI; works from the command line too)"""
import argparse
import json
import os
import re
import sys
import time

from . import out_dir, settings
from . import space as sp

USAGE_HEAD = 'Usage profile: found by hand in libswisp_tuning_tool (live view).'
USAGE_NOTE = ("Takes the place of the shipped usage profile, so it holds every key that profile\n"
              "sets as well as the changes. Copy to /var/lib/nexell_swisp/usage/<name>.yaml and pass\n"
              "that as ProfileParams::usage_profile. Do not also put these keys in overrides.yaml.")


def _json(o):
    print(json.dumps(o, ensure_ascii=False), flush=True)


def cmd_state(a):
    _json({'settings': settings(), 'params': sp.isp_params(), 'out_dir': out_dir()})


def cmd_write_overrides(a):
    """ISP panel values -> overrides file (to reopen the live session)."""
    v = sp.parse_variant(a.variant_json)
    vid = sp.variant_id(v)
    if not v:
        return _json({'path': '', 'id': 'base', 'desc': 'shipped defaults', 'variant': {}})
    p = sp.write_overrides(v, os.path.join(out_dir(), 'live', f'live_{vid}.yaml'),
                           header=f'{vid}: {sp.describe(v, ascii=True)}')
    _json({'path': p, 'id': vid, 'desc': sp.describe(v), 'variant': v})


def cmd_export(a):
    """ISP panel values -> nexell_swisp config files.
      <name>_overrides.yaml   for /var/lib/nexell_swisp/overrides.yaml (or ProfileParams::overrides)
      <name>_usage.yaml       a usage profile (in place of profiles/usage/view.yaml, ProfileParams::usage_profile)
      <name>_isp_config.yaml  readIspConfig() form (applied at run time with setConfig())
    """
    v = sp.parse_variant(a.variant_json)
    vid = sp.variant_id(v)
    name = re.sub(r'[^A-Za-z0-9_.-]', '_', a.name or 'manual')
    d = a.out or out_dir()
    head = (f'libswisp_tuning_tool {time.strftime("%Y-%m-%d %H:%M")}\n'
            f'{vid}: {sp.describe(v, ascii=True)}')
    files = {
        'overrides': sp.write_overrides(v, os.path.join(d, f'{name}_overrides.yaml'),
                                        header=head + '\nCopy to /var/lib/nexell_swisp/overrides.yaml '
                                                      '(or ProfileParams::overrides). Reopen to apply.'),
        # A usage profile replaces the shipped one, so it holds the shipped usage keys too.
        'usage': sp.write_overrides(sp.usage_variant(v), os.path.join(d, f'{name}_usage.yaml'),
                                    header=USAGE_HEAD + '\n' + head + '\n' + USAGE_NOTE, kind='usage'),
    }
    iso = {k: x for k, x in v.items() if k.startswith('isp_config.')}
    if iso:
        files['isp_config'] = sp.write_overrides(
            iso, os.path.join(d, f'{name}_isp_config.yaml'),
            header=head + "\nreadIspConfig() over the session's config(), then setConfig().",
            kind='usage', root_only='isp_config')
    print(f'[swisp_live] {vid} {sp.describe(v)}')
    for k, p in files.items():
        print(f'  {k:<11} {p}')


def cmd_load(a):
    """Config file -> the panel values it gives (JSON), for the GUI's Load button."""
    try:
        kind, v = sp.load_file(os.path.abspath(os.path.expanduser(a.file)), a.kind)
    except (OSError, ValueError, RuntimeError) as e:
        return _json({'error': str(e)})
    panel = {p['key'] for sec in sp.isp_params() for p in sec['params']}
    _json({'file': a.file, 'kind': kind, 'id': sp.variant_id(v), 'desc': sp.describe(v), 'variant': v,
           'outside_panel': sorted(k for k in v if k not in panel)})


def main(argv=None):
    ap = argparse.ArgumentParser(prog='swisp_live')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('state', help='(GUI) settings + ISP panel items as JSON')
    p.set_defaults(fn=cmd_state)
    p = sub.add_parser('write-overrides', help='(GUI) ISP values JSON -> overrides file path JSON')
    p.add_argument('--variant-json', required=True)
    p.set_defaults(fn=cmd_write_overrides)
    p = sub.add_parser('export', help='ISP values JSON -> the three config files')
    p.add_argument('--variant-json', required=True)
    p.add_argument('--name', default='manual')
    p.add_argument('--out', help='output folder (default: settings.yaml out_dir)')
    p.set_defaults(fn=cmd_export)
    p = sub.add_parser('load', help='(GUI) config file -> the panel values it gives, as JSON')
    p.add_argument('--file', required=True)
    p.add_argument('--kind', default='auto', choices=('auto',) + sp.FILE_KINDS)
    p.set_defaults(fn=cmd_load)
    a = ap.parse_args(argv)
    a.fn(a)


if __name__ == '__main__':
    sys.exit(main())
