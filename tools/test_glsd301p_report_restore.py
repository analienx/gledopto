#!/usr/bin/env python3
"""Hosted test of the reporting-table restore path (SDK patch P8).

Builds tests/host/report_restore_harness.c twice from whole, unmodified
function bodies: once with the P8-patched zcl_nv.c (every corrupt, foreign
or ED-009 table must be handled, no sanitizer finding) and once with the
pristine zcl_nv.c, where an oversized reportNum must overflow the table
(AddressSanitizer), proving the defect P8 removes is real.
"""
import argparse
from pathlib import Path
import re
import subprocess


def function(text, name):
    match = re.search(r'(?m)^(?:_CODE_ZCL_ )?(?:static )?(?:bool|void|u8|nv_sts_t) '
                      + name + r'\([^;]*?\)\s*\{', text)
    if not match:
        raise ValueError('missing function ' + name)
    start = text.index('{', match.start())
    depth = 0
    for token in re.finditer(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]',
                             text[start:], re.S):
        value = token.group()
        if value == '{':
            depth += 1
        if value == '}':
            depth -= 1
            if depth == 0:
                return text[match.start():start + token.end()]
    raise ValueError('unbalanced function ' + name)


def typedef(text, name):
    end = re.search(r'\}\s*' + name + r'\s*;', text)
    if not end:
        raise ValueError('missing typedef ' + name)
    start = text.rindex('typedef', 0, end.start())
    return text[start:end.end()]


def define(text, name):
    return re.search(r'(?m)^#define\s+' + name + r'\s+[^\n]+', text).group()


def generate(root, sdk, nv_source):
    zcl_h = (sdk/'zigbee/zcl/zcl.h').read_text()
    const_h = (sdk/'zigbee/zcl/zcl_const.h').read_text()
    nv_h = (sdk/'proj/drivers/drv_nv.h').read_text()
    reporting = (sdk/'zigbee/zcl/zcl_reporting.c').read_text()
    target = (root/'firmware/glsd301p-ed/glsd301p_telink_target.c').read_text()
    stack = (root/'firmware/glsd301p-ed/stack_cfg.h').read_text()
    defs = [
        define(stack, 'ZCL_REPORTING_TABLE_NUM'),
        define(zcl_h, 'REPORTABLE_CHANGE_MAX_ANALOG_SIZE'),
        define(const_h, 'ACCESS_CONTROL_READ'),
        define(const_h, 'ACCESS_CONTROL_REPORTABLE'),
        typedef(nv_h, 'nv_sts_t'),
        typedef(zcl_h, 'zclAttrInfo_t'),
        typedef(zcl_h, 'reportCfgInfo_t'),
        typedef(zcl_h, 'zcl_reportingTab_t'),
    ]
    bodies = [
        function(reporting, 'zcl_reportCfgInfoEntryClear'),
        function(nv_source.read_text(), 'zcl_reportingTab_restore'),
        function(reporting, 'zcl_reportingTabInit'),
        function(target, 'glsd_report_attr_ok'),
        function(target, 'glsd301p_report_restore_accept'),
    ]
    template = (root/'tests/host/report_restore_harness.c').read_text()
    return (template.replace('/* TARGET_DEFINES */', '\n'.join(defs))
                    .replace('/* TARGET_BODIES */', '\n\n'.join(bodies)))


def build(root, sdk, nv_source, out, name):
    source = out/(name + '.c')
    source.write_text(generate(root, sdk, nv_source))
    exe = out/name
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    '-Isrc', str(source), 'src/glsd301p_reporting.c', '-o', str(exe)],
                   cwd=root, check=True)
    return exe


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--sdk-root', type=Path, required=True,
                   help='SDK tree with the pinned patches applied')
    p.add_argument('--pristine-nv', type=Path, required=True,
                   help='unpatched zigbee/zcl/zcl_nv.c')
    p.add_argument('--out', type=Path, required=True)
    a = p.parse_args()
    root = Path(__file__).resolve().parents[1]
    sdk = a.sdk_root.resolve()
    out = a.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    patched_nv = sdk/'zigbee/zcl/zcl_nv.c'
    if 'GLSD301P P8' not in patched_nv.read_text():
        raise SystemExit('ERROR: zcl_nv.c is not P8-patched')
    if 'GLSD301P P8' in a.pristine_nv.read_text():
        raise SystemExit('ERROR: pristine zcl_nv.c already carries P8')

    patched = build(root, sdk, patched_nv, out, 'report_restore_patched')
    result = subprocess.run([str(patched)], text=True, capture_output=True)
    print(result.stdout + result.stderr)
    if result.returncode != 0 or 'REPORT_RESTORE_P8=PASS' not in result.stdout:
        raise SystemExit('ERROR: P8 restore harness failed')

    pristine = build(root, sdk, a.pristine_nv.resolve(), out, 'report_restore_pristine')
    result = subprocess.run([str(pristine), 'overflow'], text=True, capture_output=True)
    if result.returncode == 0 or 'AddressSanitizer' not in result.stderr:
        print(result.stdout + result.stderr)
        raise SystemExit('ERROR: pristine restore overflow did not reproduce')
    finding = re.search(r'AddressSanitizer: [A-Za-z-]+', result.stderr).group()
    print('REPORT_RESTORE_PRISTINE_REPRO=OK ' + finding)
    print('REPORT_RESTORE=PASS')


if __name__ == '__main__':
    main()
