#!/usr/bin/env python3
"""Exercise the production ZRAM boot block against a temporary sysfs tree."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / 'bin/init.qcom.post_boot.sh'


class ZramBootTest(unittest.TestCase):
    def run_boot(self, *, active=False, initialized=False, disksize_fails=False,
                 format_fails=False, secondary=True, secondary_fails=False, memory_kb=7723852,
                 dedup='0', dedup_readonly=False):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            zram = root / 'sys/block/zram0'
            zram.mkdir(parents=True)
            (root / 'dev/block').mkdir(parents=True)
            (root / 'dev/block/zram0').write_text('')
            (root / 'proc/sys/vm').mkdir(parents=True)
            (root / 'proc/meminfo').write_text(f'MemTotal:       {memory_kb:8d} kB\n')
            (root / 'proc/swaps').write_text('Filename Type Size Used Priority\n' +
                ('/dev/block/zram0 partition 4194300 42 32758\n' if active else ''))
            (zram / 'comp_algorithm').write_text('lzo [lz4] zstd\n')
            if secondary:
                (zram / 'recomp_algorithm').write_text('')
            (zram / 'use_dedup').write_text(f'{dedup}\n')
            if dedup_readonly:
                (zram / 'use_dedup').chmod(0o444)
            (zram / 'initstate').write_text('1\n' if initialized else '0\n')
            disk = zram / 'disksize'
            disk.write_text('4294967296\n' if initialized else '0\n')
            lmk = root / 'sys/module/lowmemorykiller/parameters'
            lmk.mkdir(parents=True)
            calls = root / 'calls'
            source = SCRIPT.read_text().split('function configure_zram() {', 1)[1]
            source = 'function configure_zram() {' + source.split(
                '\n# Core control parameters on silver', 1)[0]
            source = re.sub(r'(?<![A-Za-z0-9_.-])(/sys/|/proc/|/dev/block/)',
                            lambda match: str(root) + match.group(1), source)
            # The temporary tree cannot hold a device node; use a regular file
            # for the block-device presence check.
            source = source.replace('[ -b ', '[ -e ', 1)
            prelude = f'''echo() {{
    if [ "$*" = "algo=zstd priority=1" ]; then
        [ "$(cat "{disk}")" = 0 ] || return 1
        [ {1 if secondary_fails else 0} = 0 ] || return 1
    fi
    if [ "$*" = 4294967296 ] && [ {1 if disksize_fails else 0} = 1 ]; then
        return 1
    fi
    builtin echo "$@"
}}
\ngetprop() {{ :; }}
mkswap() {{ echo mkswap >> "{calls}"; return {1 if format_fails else 0}; }}
swapon() {{ echo swapon >> "{calls}"; }}
'''
            result = subprocess.run(['bash', '-c', prelude + source + '\nconfigure_memory_parameters'],
                                    capture_output=True, text=True)
            values = {p.name: p.read_text().strip() for p in zram.iterdir()
                      if p.is_file() and not p.is_symlink()}
            return result.returncode, values, calls.read_text().splitlines() if calls.exists() else []

    def test_secondary_selected_before_initialization(self):
        status, values, calls = self.run_boot()
        self.assertEqual(status, 0)
        self.assertEqual(values['comp_algorithm'], 'lz4')
        self.assertEqual(values['recomp_algorithm'], 'algo=zstd priority=1')
        self.assertEqual(values['use_dedup'], '0')
        self.assertEqual(values['disksize'], '4294967296')
        self.assertEqual(calls, ['mkswap', 'swapon'])

    def test_active_swap_is_not_reconfigured_or_formatted(self):
        status, values, calls = self.run_boot(active=True, initialized=True)
        self.assertEqual(status, 0)
        self.assertEqual(values['comp_algorithm'], 'lzo [lz4] zstd')
        self.assertEqual(values['recomp_algorithm'], '')
        self.assertEqual(calls, [])

    def test_initialized_inactive_device_is_not_formatted(self):
        _, values, calls = self.run_boot(initialized=True)
        self.assertEqual(values['comp_algorithm'], 'lzo [lz4] zstd')
        self.assertEqual(calls, [])

    def test_disksize_failure_prevents_format_and_activation(self):
        status, _, calls = self.run_boot(disksize_fails=True)
        self.assertEqual(status, 0)
        self.assertEqual(calls, [])

    def test_format_failure_prevents_activation(self):
        status, _, calls = self.run_boot(format_fails=True)
        self.assertEqual(status, 0)
        self.assertEqual(calls, ['mkswap'])

    def test_secondary_interface_absent_keeps_primary_swap(self):
        status, values, calls = self.run_boot(secondary=False)
        self.assertEqual(status, 0)
        self.assertEqual(values['comp_algorithm'], 'lz4')
        self.assertEqual(calls, ['mkswap', 'swapon'])

    def test_secondary_failure_keeps_primary_swap(self):
        status, values, calls = self.run_boot(secondary_fails=True)
        self.assertEqual(status, 0)
        self.assertEqual(values['comp_algorithm'], 'lz4')
        self.assertEqual(calls, ['mkswap', 'swapon'])

    def test_read_only_zero_use_dedup_keeps_zram_setup(self):
        status, values, calls = self.run_boot(dedup='0', dedup_readonly=True)
        self.assertEqual(status, 0)
        self.assertEqual(values['use_dedup'], '0')
        self.assertEqual(values['disksize'], '4294967296')
        self.assertEqual(calls, ['mkswap', 'swapon'])

    def test_enabled_use_dedup_is_disabled_before_initialization(self):
        status, values, calls = self.run_boot(dedup='1')
        self.assertEqual(status, 0)
        self.assertEqual(values['use_dedup'], '0')
        self.assertEqual(values['disksize'], '4294967296')
        self.assertEqual(calls, ['mkswap', 'swapon'])

    def test_unwritable_enabled_use_dedup_still_keeps_zram_setup(self):
        status, values, calls = self.run_boot(dedup='1', dedup_readonly=True)
        self.assertEqual(status, 0)
        self.assertEqual(values['use_dedup'], '1')
        self.assertEqual(values['disksize'], '4294967296')
        self.assertEqual(calls, ['mkswap', 'swapon'])

    def test_existing_ram_capacity_tiers_are_preserved(self):
        for memory, size in ((3800000, 2684354560), (5800000, 3221225472),
                             (7723852, 4294967296), (11500000, 5368709120)):
            with self.subTest(memory=memory):
                _, values, _ = self.run_boot(memory_kb=memory)
                self.assertEqual(values['disksize'], str(size))


if __name__ == '__main__':
    unittest.main()
