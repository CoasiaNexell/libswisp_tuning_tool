# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 CoAsia Nexell Co., Ltd.
"""swisp_live: the Python half of the Nexell SW ISP live tuner.

The GUI (native/gui, build/swisp_tuning_tool) runs it as `python3 -m swisp_live <command>`.
  state            settings + ISP panel items (with shipped defaults) as JSON
  write-overrides  ISP panel values -> an overrides file (the live session opens over it)
  export           ISP panel values -> three config files (<name>_overrides.yaml, _usage.yaml, _isp_config.yaml)
"""
import os

import yaml

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONFIG = os.path.join(ROOT, 'config')


# Per-user settings over config/settings.yaml, key by key (an installed copy's
# config/ is root-owned): cameras, depth models_dir, out_dir, ...
USER_SETTINGS = os.path.expanduser('~/.config/swisp_live/settings.yaml')


# S5K3LU sensor modes by size (the GUI's mode list).
MODES = {(4000, 3000): 0, (2000, 1500): 1, (1920, 1440): 2, (1920, 1080): 3,
         (1280, 960): 4, (1280, 720): 5, (640, 480): 6}


def _read_cv_yaml(p):
    with open(p) as f:
        txt = '\n'.join(l for l in f.read().splitlines() if not l.startswith('%YAML') and l.strip() != '---')
    return yaml.safe_load(txt) or {}


def cndcam_config(path):
    """cndcam_viewer's cndcam_config.yaml -> the settings it decides, as cndcam_viewer
    reads them: cameras, capture size and fps (-> sensor mode), depth engine, auto
    open, and the NSDNet engine table (files relative to the config's folder).
    Returns (settings to put over ours, notes)."""
    doc = (_read_cv_yaml(path) or {}).get('cndcam_viewer_config') or {}
    st = doc.get('startup') or {}
    cns = st.get('cns') or {}
    over, depth, notes = {}, {}, []
    if st.get('session', 'cns') != 'cns':
        notes.append(f"startup.session is '{st.get('session')}'; this tool runs the CNS cameras only")
    for k, side in (('left_camera', 'left'), ('right_camera', 'right')):
        if isinstance(cns.get(k), int) and cns[k] >= 0:
            over[side] = f'/dev/video{cns[k]}'
    if cns.get('width') and cns.get('height'):
        m = MODES.get((int(cns['width']), int(cns['height'])))
        if m is None:
            notes.append(f"capture size {cns['width']}x{cns['height']} is no S5K3LU mode; mode from settings.yaml")
        else:
            over['sensor_mode'] = m
    if cns.get('fps'):
        over['fps'] = int(cns['fps'])
    if cns.get('depth_engine'):
        depth['backend'] = str(cns['depth_engine'])
    if 'auto_apply' in cns:
        over['autostart'] = bool(int(cns['auto_apply']))
    base = os.path.dirname(os.path.abspath(path))
    table = []
    for g in ((doc.get('depth_engines') or {}).get('nsdnet') or {}).get('engines') or []:
        for e in g.get('sizes') or []:
            f = str(e.get('file', ''))
            table.append({'baseline_mm': float(g.get('baseline_mm', 0)), 'width': int(e.get('width', 0)),
                          'height': int(e.get('height', 0)),
                          'file': os.path.normpath(f if os.path.isabs(f) else os.path.join(base, f))})
    if table:
        depth['engine'] = 'auto'
        depth['engines'] = table
    if depth:
        over['depth'] = depth
    return over, notes


def _merge(s, u):
    for k, v in u.items():
        if isinstance(v, dict) and isinstance(s.get(k), dict):
            s[k] = {**s[k], **v}
        else:
            s[k] = v


def settings():
    """config/settings.yaml < ~/.config/swisp_live/settings.yaml < cndcam_config.yaml
    (when `cndcam_config` names one: what cndcam_viewer starts with, the tool starts with)."""
    with open(os.path.join(CONFIG, 'settings.yaml')) as f:
        s = yaml.safe_load(f) or {}
    if os.path.exists(USER_SETTINGS):
        with open(USER_SETTINGS) as f:
            _merge(s, yaml.safe_load(f) or {})
    p = os.path.expanduser(str(s.get('cndcam_config') or ''))
    if p:
        if os.path.exists(p):
            try:
                over, notes = cndcam_config(p)
                _merge(s, over)
                s['cndcam_config_used'] = p
                s['cndcam_config_notes'] = notes
            except (OSError, yaml.YAMLError, ValueError, TypeError, AttributeError) as e:
                s['cndcam_config_notes'] = [f'{p}: not read ({e}); settings.yaml values used']
        else:
            s['cndcam_config_notes'] = [f'{p}: not found; settings.yaml values used']
    return s


def out_dir():
    """settings out_dir. Relative: from the repository when it is writable, else
    from ~/swisp_live (the installed package lives in a root-owned /opt)."""
    d = os.path.expanduser(str(settings().get('out_dir') or 'out'))
    if os.path.isabs(d):
        return d
    base = ROOT if os.access(ROOT, os.W_OK) else os.path.expanduser('~/swisp_live')
    return os.path.join(base, d)
