#!/usr/bin/env python3
"""Apply and enforce the BK7231N internal-flash 64 KiB filesystem budget."""
import argparse
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]

def limits():
	text = (ROOT / 'src/hal/hal_ota.h').read_text()
	values = {}
	for name in ('BK7231N_APP_PHYSICAL_START', 'BK7231N_LFS_START'):
		match = re.search(r'^#define\s+' + name + r'\s+(0x[0-9A-Fa-f]+)u?\s*$', text, re.M)
		if not match:
			raise SystemExit('Missing layout constant: ' + name)
		values[name] = int(match[1], 16)
	return values['BK7231N_APP_PHYSICAL_START'], values['BK7231N_LFS_START']

def replace_once(path, old, new):
	data = path.read_bytes()
	old = old.replace('\n', '\r\n').encode() if b'\r\n' in data else old.encode()
	new = new.replace('\n', '\r\n').encode() if b'\r\n' in data else new.encode()
	if new in data:
		return
	if data.count(old) != 1:
		raise SystemExit('Unexpected SDK input: ' + str(path))
	path.write_bytes(data.replace(old, new, 1))

def configure(mode):
	start, end = limits()
	# Leave one encoding block for the vendor encoder's appended image framing.
	maximum = (end - start) // 34 * 32 - 32
	if mode == 'normal':
		base = ROOT / 'sdk/OpenBK7231N/platforms/bk7231n/bk7231n_os'
		linkers = [(base / 'beken378/build/bk7231n_ota.ld', '2M - 64k')]
		build = base / 'build.sh'
		replace_once(build, './${BEKEN_PACK} config.json\n\necho "End Combined"',
			'python3 ../../../../../../../platforms/BK7231N/lfs64_build.py check '
			'"${APP_BIN_NAME}_${APP_VERSION}.bin" "${APP_BIN_NAME}_${APP_VERSION}_enc.bin"\n'
			'./${BEKEN_PACK} config.json\n\necho "End Combined"')
	else:
		base = ROOT / 'sdk/beken_freertos_sdk'
		linkers = [(base / 'build/bk7231n_bsp.lds', '1912K'),
			(base / 'build/bk7231n.lds', '2M')]
		build = base / 'build.sh'
		replace_once(build, 'make $SOC -j $(nproc) USER_SW_VER=$VERSION',
			'make $SOC -j $(nproc) USER_SW_VER=$VERSION || exit $?\n'
			'if [ "$SOC" = "bk7231n" ]; then\n'
			'\tpython3 ../../platforms/BK7231N/lfs64_build.py check '
			'out/bsp.bin out/bk7231_bsp_enc.bin || exit $?\n'
			'fi')
	for path, previous in linkers:
		replace_once(path, 'LENGTH = ' + previous,
			'LENGTH = 0x%X /* BK7231N_LFS64 image budget */' % maximum)
	print('BK7231N LFS64 %s linker and package guards ready; raw ceiling=%u' % (mode, maximum))

def check(raw_path, encoded_path):
	start, end = limits()
	raw = raw_path.stat().st_size
	encrypted = encoded_path.stat().st_size
	encoded = ((encrypted + 31) // 32) * 34
	installed = ((raw + 31) // 32) * 34
	if not raw or not encoded or max(installed, encoded) > end - start:
		raise SystemExit('BK7231N image overlaps reserved LittleFS: raw=%u encoded=%u ceiling=0x%X' %
			(raw, encoded, end))
	print('BK7231N LFS64 budget PASS: raw=%u encrypted=%u flash_encoded_upper_bound=%u end=0x%X LFS_start=0x%X' %
		(raw, encrypted, encoded, start + encoded, end))

if __name__ == '__main__':
	parser = argparse.ArgumentParser()
	sub = parser.add_subparsers(dest='command', required=True)
	config = sub.add_parser('configure')
	config.add_argument('mode', choices=('normal', 'alt'))
	verify = sub.add_parser('check')
	verify.add_argument('raw', type=Path)
	verify.add_argument('encoded', type=Path)
	args = parser.parse_args()
	if args.command == 'configure':
		configure(args.mode)
	else:
		check(args.raw, args.encoded)
