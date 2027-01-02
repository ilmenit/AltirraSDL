"""
Altirra Cartridge Test Builder
Copyright (C) 2026 Avery Lee

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <http://www.gnu.org/licenses/>.
"""

import struct
import sys
import os
from collections.abc import Callable

class DontCare():
    pass

class NotRam():
    pass

# Used to tag a region of memory that has undefined contents and should not
# be tested at all.
DONT_CARE = DontCare()

# Used to tag a region of memory has poorly defined contents but is known not
# to be RAM. This typically means a region claimed by the cartridge via RD4/RD5
# but containing something other than RAM or ROM like open bus or a bus conflict
# between two ROMs. The region is still known to not contain RAM and is tested
# as such.
NOT_RAM = NotRam()

#===============================================================================

def char_to_internal(ch: int) -> int:
    """
    Convert a character ordinal value from ATASCII to INTERNAL.
    """

    section = ch & 0x60
    if section == 0x00:
        ch += 0x40
    elif section == 0x20:
        ch -= 0x20
    elif section == 0x40:
        ch -= 0x20

    return ch

def to_internal(s: str):
    """
    Convert an ASCII string to Atari INTERNAL encoding.
    """
    return bytes([char_to_internal(ch) for ch in s.encode('ascii')])

#===============================================================================
# Control helpers
#
# Control functions return either one of two values:
#   - None if the cartridge does not respond to the access.
#   - A 4-list [a, b, c, d] with the contents of the $8xxx, $9xxx, $Axxx, and
#     $Bxxx sections.
#     - 0-255 indicates a specific bank of ROM.
#     - None means the section isn't mapped (RD4/RD5 unasserted).
#     - DONT_CARE disables checking of the section.
#     - NOT_RAM indicates indeterminate but non-RAM contents.
#
# The helpers below make it easier to construct the 4-lists for common banking
# configurations.
#

def bank8k(bank_id: int|None) -> list[int|None]:
    """
    Return a banking state for an 8K bank selected in $A000-BFFF.
    """
    return [None, None, bank_id, bank_id]

def bank8k8k(bank_id_89: int|None, bank_id_AB: int|None) -> list[int|None]:
    """
    Return a banking state for separate 8K banks selected in $8000-9FFF and
    $A000-BFFF.
    """
    return [bank_id_89, bank_id_89, bank_id_AB, bank_id_AB]

def bank16k(bank_id: int|None) -> list[int|None]:
    """
    Return a banking state for 16K banks selected in $8000-BFFF.
    """
    return [bank_id, bank_id, bank_id, bank_id]

#===============================================================================

def create_test(template, output_dir:str, cart_id:int, description:str, cart_size:str,
                control: Callable[[int], list|None], cctl_mode = None, cctl_valid_range=(0, 0x100), bank_type = '8k',
                preselect_range = None, permute = None,
                right_slot = False):
    """
    Create a test cartridge.

    template        -- 4K baseline test ROM assembled from carttest.s.
    output_dir      -- output directory for cartridge image
    cart_id         -- .CAR file type ID
    description     -- ASCII string to display as the cartridge type description in the test screen
    cart_size       -- size of the cartridge ROM, in bytes
    control         -- function taking address or data byte for CCTL access and returning bank state as [8, 9, A, B] for 4K memory chunks, or None if access ignored
    cctl_mode       -- determines CCTL banking behavior:
        'access' changes bank based on address low byte of CCTL read or write; write data is ignored
        'write' changes bank based on address low byte of CCTL writes only, reads ignored; write data is ignored
        'data' changes bank based on data written to CCTL
    cctl_valid_range -- specifies (start, end) tuple for addresses used for cctl_mode='data'; addresses <start or >= end are tested as ignored by banking logic
    bank_type       -- changes grouping of sections into banks; valid values '4k', '8k', or '16k'
    preselect_range -- (start, end) range or [values...] to preselect before each test, to check don't-care cases. Increments through valid range if None
    permute         -- optional function to transform final raw cartridge ROM, without CAR header
    right_slot      -- if True, test program is modified to boot as an 800-only right slot cartridge
    """

    bank = bytearray(template)

    # compute bank count
    if bank_type == '16k':
        bank_size = 16384
        bank = bank*4
    elif bank_type == '8k':
        bank_size = 8192
        bank = bank*2
    elif bank_type == '4k':
        bank_size = 4096

    num_banks = cart_size // bank_size

    use_255_bank_encoding = False
    if num_banks > 128:
        use_255_bank_encoding = True

    test_mode = None

    if cctl_mode == 'access':
        test_mode = 0x40
    elif cctl_mode == 'write':
        test_mode = 0x00
    elif cctl_mode == 'data':
        test_mode = 0x80
    else:
        raise ValueError("cctl_mode must be 'access', 'write', or 'data'")

    if use_255_bank_encoding:
        test_mode += 1

    bank[-16] = test_mode

    bank[-13] = cctl_valid_range[0]
    bank[-12] = cctl_valid_range[1] & 0xFF

    bank[-56:-16] = (b'\x00\x00' + to_internal(description) + b'\x00'*40)[0:40]

    # write section signatures
    section_sigs = None

    if bank_type == '16k':
        section_sigs = [0, 1, 2, 3]
    elif bank_type == '8k':
        section_sigs = [2, 3, 2, 3]
    elif bank_type == '4k':
        section_sigs = [3, 3, 3, 3]
    else:
        raise ValueError("bank_size must be one of: 4k, 8k, 16k")

    bank[-11:-7] = bytes(section_sigs)

    # compute preselect vector, which is used to validate dont-care bank IDs
    if preselect_range is None:
        preselect_range = cctl_valid_range

    if isinstance(preselect_range, tuple):
        preselect = [preselect_range[0] + (i*13 % (preselect_range[1] - preselect_range[0])) for i in range(0,256)]
    elif isinstance(preselect_range, list):
        preselect = (preselect_range * 256)[0:256]
    else:
        raise ValueError("preselect must either be a tuple (start,end) or list of bank IDs to repeat")

    bank[-0x200:-0x100] = bytes(preselect)

    # if this is a right slot cartridge, patch the cart init/run vectors
    if right_slot:
        bank[-1] = bank[-1] - 0x20
        bank[-5] = bank[-5] - 0x20

    # write test vectors
    for bank_id in range(0, 256):
        bank_state = control(bank_id)

        # check if the cart ignores this bank ID
        if bank_state is None:
            # yes -- replace it with the preselected state
            preselect_id = preselect[bank_id]
            bank_state = control(preselect_id)

            if bank_state is None:
                raise ValueError("Control returned no response for bank ID 0x{:02X} -> preselected bank ID 0x{:02X}".format(bank_id, preselect_id))

        for i in range(0, 4):
            section_state = bank_state[i]

            if section_state is None:
                section_state = 0xFF
            elif not isinstance(section_state, int):
                if use_255_bank_encoding:
                    raise ValueError("DONT_CARE or NOT_RAM encoding cannot be used with >128 banks")
                elif section_state is DONT_CARE:
                    section_state = 0x80
                elif section_state is NOT_RAM:
                    section_state = 0x81
                else:
                    raise ValueError("Invalid section state found in banking state")

            bank[-0x600 + 0x100*i + bank_id] = section_state

    # clone and tag banks
    car_data = bank * num_banks

    for i in range(0, num_banks):
        if bank_type == '16k':
            car_data[i*bank_size+0x0000] = i
            car_data[i*bank_size+0x0001] = i^255
            car_data[i*bank_size+0x0002] = 0
            car_data[i*bank_size+0x1000] = i
            car_data[i*bank_size+0x1001] = i^255
            car_data[i*bank_size+0x1002] = 1
            car_data[i*bank_size+0x2000] = i
            car_data[i*bank_size+0x2001] = i^255
            car_data[i*bank_size+0x2002] = 2
            car_data[i*bank_size+0x3000] = i
            car_data[i*bank_size+0x3001] = i^255
            car_data[i*bank_size+0x3002] = 3
        elif bank_type == '8k':
            car_data[i*bank_size+0x0000] = i
            car_data[i*bank_size+0x0001] = i^255
            car_data[i*bank_size+0x0002] = 2
            car_data[i*bank_size+0x1000] = i
            car_data[i*bank_size+0x1001] = i^255
            car_data[i*bank_size+0x1002] = 3
        elif bank_type == '4k':
            car_data[i*bank_size+0x0000] = i
            car_data[i*bank_size+0x0001] = i^255
            car_data[i*bank_size+0x0002] = 3

    if permute is not None:
        car_data = permute(car_data)

    # write CAR image
    car = b'CART' + struct.pack('>III', cart_id, sum(car_data), 0) + car_data

    with open(os.path.join(output_dir, 'cart-test-{}.car'.format(cart_id)), 'wb') as f:
        f.write(car)

#===============================================================================

def permute_atrax_sdx(data):
    """
    Permute cartridge data from computer view to EPROM view based on the
    address/data line routing used in Atrax SDX cartridges.
    """

    # permute address lines from computer to EPROM order
    # At -> Epr
    # A10 -> A0
    # A11 -> A1
    # A12 -> A2
    # A9 -> A3
    # A8 -> A4
    # A7 -> A5
    # A0 -> A6
    # A1 -> A7
    # A6 -> A8
    # A13 -> A9
    # A15 -> A10
    # A14 -> A11
    # A2 -> A12
    # A5 -> A13
    # A4 -> A14
    # A3 -> A15
    # A16 -> A16
    address_permute_lo = [0]*256
    address_permute_hi = [0]*256

    for i in range(0, 256):
        v = 0
        if i & 0x01: v += 0x0400
        if i & 0x02: v += 0x0800
        if i & 0x04: v += 0x1000
        if i & 0x08: v += 0x0200
        if i & 0x10: v += 0x0100
        if i & 0x20: v += 0x0080
        if i & 0x40: v += 0x0001
        if i & 0x80: v += 0x0002
        address_permute_lo[i] = v

    for i in range(0, 256):
        v = 0
        if i & 0x01: v += 0x0040
        if i & 0x02: v += 0x2000
        if i & 0x04: v += 0x8000
        if i & 0x08: v += 0x4000
        if i & 0x10: v += 0x0004
        if i & 0x20: v += 0x0020
        if i & 0x40: v += 0x0010
        if i & 0x80: v += 0x0008
        address_permute_hi[i] = v

    # permute data lines from computer to EPROM order
    # At -> Epr
    # D0 -> D4
    # D1 -> D0
    # D2 -> D5
    # D3 -> D1
    # D4 -> D7
    # D5 -> D6
    # D6 -> D3
    # D7 -> D2
    data_permute = [0]*256

    for i in range(0, 256):
        v = 0
        if i & 0x01: v += 0x10
        if i & 0x02: v += 0x01
        if i & 0x04: v += 0x20
        if i & 0x08: v += 0x02
        if i & 0x10: v += 0x80
        if i & 0x20: v += 0x40
        if i & 0x40: v += 0x08
        if i & 0x80: v += 0x04
        data_permute[i] = v

    return bytes([data_permute[data[address_permute_lo[i & 0xFF] + address_permute_hi[(i >> 8) & 0xFF] + (i & 0xF0000)]] for i in range(0, len(data))])

def permute_atrax_128k(data):
    """
    Permute cartridge data from computer view to EPROM view based on the
    address/data line routing used in Atrax 128K cartridges.
    """

    # permute address lines from computer to EPROM order
    # At -> Epr
    # A4 -> A0
    # A5 -> A1
    # A6 -> A2
    # A7 -> A3
    # A8 -> A4
    # A0 -> A5
    # A1 -> A6
    # A2 -> A7
    # A9 -> A8
    # A12 -> A9
    # A10 -> A10
    # A11 -> A11
    # A3 -> A12
    # A13 -> A13
    # A14 -> A14
    # A15 -> A15
    # A16 -> A16
    address_permute_lo = [0]*256
    address_permute_hi = [0]*256

    for i in range(0, 256):
        v = 0
        if i & 0x01: v += 0x0010
        if i & 0x02: v += 0x0020
        if i & 0x04: v += 0x0040
        if i & 0x08: v += 0x0080
        if i & 0x10: v += 0x0100
        if i & 0x20: v += 0x0001
        if i & 0x40: v += 0x0002
        if i & 0x80: v += 0x0004
        address_permute_lo[i] = v

    for i in range(0, 256):
        v = 0
        if i & 0x01: v += 0x0200
        if i & 0x02: v += 0x1000
        if i & 0x04: v += 0x0400
        if i & 0x08: v += 0x0800
        if i & 0x10: v += 0x0008
        if i & 0x20: v += 0x2000
        if i & 0x40: v += 0x4000
        if i & 0x80: v += 0x8000
        address_permute_hi[i] = v

    # permute data lines from computer to EPROM order
    # At -> Epr
    # D0 -> D5
    # D1 -> D6
    # D2 -> D2
    # D3 -> D4
    # D4 -> D0
    # D5 -> D1
    # D6 -> D7
    # D7 -> D3
    data_permute = [0]*256

    for i in range(0, 256):
        v = 0
        if i & 0x01: v += 0x20
        if i & 0x02: v += 0x40
        if i & 0x04: v += 0x04
        if i & 0x08: v += 0x10
        if i & 0x10: v += 0x01
        if i & 0x20: v += 0x02
        if i & 0x40: v += 0x80
        if i & 0x80: v += 0x08
        data_permute[i] = v

    return bytes([data_permute[data[address_permute_lo[i & 0xFF] + address_permute_hi[(i >> 8) & 0xFF] + (i & 0xF0000)]] for i in range(0, len(data))])

#===============================================================================

def run():
    args = sys.argv[1:]

    if "--nologo" in args:
        args.remove("--nologo")
    else:
        print("Altirra Cartridge Test Builder")
        print("Copyright (C) Avery Lee 2026. Licensed under GNU General Public License, v2 or later")
        print()

    if len(args) != 2:
        print("Usage: py [--nologo] makecarttests.py path/to/carttest.bin output-path")
        sys.exit(5)

    template_path = args[0]
    output_dir = args[1]

    with open(template_path, 'rb') as f:
        template = f.read()

    def create(*args, **kwargs):
        return create_test(template, output_dir, *args, **kwargs)

    # 8K (type 1)
    create(cart_id = 1, description = 'Type 1: 8K',
        control = lambda bank_id: bank8k(0),
        cctl_mode = 'access',
        cart_size = 8*1024)

    # 16K (type 2)
    create(cart_id = 2, description = 'Type 2: 16K',
        control = lambda bank_id: bank16k(0),
        cctl_mode = 'access',
        cart_size = 16*1024,
        bank_type = '16k')

    # DB 32K (type 5)
    create(cart_id = 5, description = 'Type 5: DB 32K',
        control = lambda bank_id: bank8k8k(bank_id & 3, 3),
        cart_size = 32*1024,
        cctl_mode = 'access')

    # OSS 034M (type 3)
    # Two ROM chip implementation. Bank IDs 1, 2, and 5-6 either select no ROM or more than one chip,
    # and are skipped as they either lead to open bus or bus conflicts.
    create(cart_id = 3, description = 'Type 3: OSS 034M',
        control = lambda bank_id: [None, None, None, None] if bank_id & 8 else [None, None, [0, NOT_RAM, NOT_RAM, 1, 2, NOT_RAM, NOT_RAM, 1][bank_id & 7], 3],
        bank_type = '4k',
        cctl_mode = 'access',
        cart_size = 16*1024,
        preselect_range = [0, 3, 4])

    # Williams 64K (type 8)
    create(cart_id = 8, description = 'Type 8: Williams 64K',
        control = lambda bank_id: bank8k(None) if (bank_id & 8) else bank8k(bank_id & 7),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 64*1024)

    # Express 64K (type 9)
    create(cart_id = 9, description = 'Type 9: Express 64K',
        control = lambda bank_id: None if (bank_id & 0xF0) != 0x70 else bank8k(None) if (bank_id & 8) else bank8k(~bank_id & 7),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 64*1024,
        cctl_valid_range = (0x70, 0x80))

    # Diamond 64K (type 10)
    create(cart_id = 10, description = 'Type 10: Diamond 64K',
        control = lambda bank_id: None if (bank_id & 0xF0) != 0xD0 else bank8k(None) if (bank_id & 8) else bank8k(~bank_id & 7),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 64*1024,
        cctl_valid_range = (0xD0, 0xE0))

    # SpartaDOS X 64K (type 11)
    create(cart_id = 11, description = 'Type 11: SpartaDOS X 64K',
        control = lambda bank_id: None if (bank_id & 0xF0) != 0xE0 else bank8k(None) if (bank_id & 8) else bank8k(~bank_id & 7),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 64*1024,
        cctl_valid_range = (0xE0, 0xF0))

    # XEGS (type 12-14, 23-25)
    for i in range(0, 6):
        cart_id = [12, 13, 14, 23, 24, 25][i]
        bank_mask = (4 << i) - 1

        create(cart_id = cart_id, description = 'Type {}: XEGS {}K'.format(cart_id, 32 << i),
            control = lambda bank_id: bank8k8k(bank_id & bank_mask, bank_mask),
            cart_size = 32*1024 << i,
            cctl_mode = 'data')

    # OSS M091 (type 15)
    # Explanation: RD5 = A0 + /A3; ROM A12 = /A12 & /latched(A3), A13 = /A12 & /latched(A0)
    create(cart_id = 15, description = 'Type 15: OSS M091',
        control = lambda bank_id: [None, None, [1, 3, 1, 3, 1, 3, 1, 3, None, 2][bank_id & 9], None if (bank_id & 9) == 8 else 0],
        bank_type = '4k',
        cctl_mode = 'access',
        cart_size = 16*1024,
        preselect_range = (0, 7))

    # Atrax 128K (type 17)
    create(cart_id = 17, description = 'Type 17: Atrax 128K',
        control = lambda bank_id: bank8k(None) if bank_id >= 128 else bank8k(bank_id & 15),
        bank_type = '8k',
        cctl_mode = 'data',
        cart_size = 128*1024)

    # Right slot 8K (type 21)
    create(cart_id = 21, description = 'Type 21: Right slot 8K',
        control = lambda bank_id: bank8k8k(0, None),
        cctl_mode = 'access',
        cart_size = 8*1024,
        right_slot = True)

    # Williams 32K (type 22)
    create(cart_id = 22, description = 'Type 22: Williams 32K',
        control = lambda bank_id: bank8k(None) if (bank_id & 8) else bank8k(bank_id & 3),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 32*1024)

    # MegaCart (26-32, 64)
    for bank_bits in range(0, 8):
        cart_id = [26, 27, 28, 29, 30, 31, 32, 64][bank_bits]
        create(cart_id = cart_id, description = 'Type {}: MegaCart {}K'.format(cart_id, 16 << bank_bits),
            control = lambda bank_id: bank16k(bank_id & ((1 << bank_bits) - 1)) if bank_id < 128 else bank16k(None),
            bank_type = '16k',
            cart_size = 16*1024 << bank_bits,
            cctl_mode = 'data')

    # Switchable XEGS (33-38)
    for i in range(0, 6):
        cart_id = 33+i
        bank_mask = (4 << i) - 1

        create(cart_id = cart_id, description = 'Type {}: Switchable XEGS {}K'.format(cart_id, 32 << i),
            control = lambda bank_id: bank8k8k(bank_id & bank_mask, bank_mask) if bank_id < 128 else bank8k8k(None, None),
            cart_size = 32*1024 << i,
            cctl_mode = 'data')

    # AtariMax (type 41-42)
    create(cart_id = 41, description = 'Type 41: AtariMax 128 KB / 1Mbit',
        control = lambda bank_id: bank8k(bank_id) if bank_id < 16 else bank8k(None) if bank_id < 32 else None,
        cart_size = 128*1024,
        cctl_mode = 'access',
        cctl_valid_range = (0, 0x20))

    create(cart_id = 42, description = 'Type 42: AtariMax 1M / 8Mbit',
        control = lambda bank_id: bank8k(bank_id) if bank_id < 128 else bank8k(None),
        cctl_mode = 'access',
        cart_size = 1024*1024)

    # SpartaDOS X 128K (type 43)
    create(cart_id = 43, description = 'Type 43: SpartaDOS X 128K',
        control = lambda bank_id: None if (bank_id & 0xE0) != 0xE0 else bank8k(None) if (bank_id & 8) else bank8k((~bank_id & 7) + ((~bank_id >> 1) & 8)),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 128*1024,
        cctl_valid_range = (0xE0, 0x100))

    # OSS 8K (type 44)
    # Explanation: RD5 = A0 + /A3; ROM A12 = /A12 & /latched(A3), A13 = /A12 & /latched(A0)
    create(cart_id = 44, description = 'Type 44: OSS 8K',
        control = lambda bank_id: [None, None, [1, 1, 1, 1, 1, 1, 1, 1, None, 0][bank_id & 9], None if (bank_id & 9) == 8 else 0],
        bank_type = '4k',
        cctl_mode = 'access',
        cart_size = 8*1024,
        preselect_range = [7, 8, 9])

    # OSS 043M (type 45)
    # Two ROM chip implementation. Bank IDs 1, 2, and 5-6 either select no ROM or more than one chip,
    # and are skipped as they either lead to open bus or bus conflicts.
    create(cart_id = 45, description = 'Type 45: OSS 043M',
        control = lambda bank_id: [None, None, None, None] if bank_id & 8 else [None, None, [0, NOT_RAM, NOT_RAM, 2, 1, NOT_RAM, NOT_RAM, 2][bank_id & 7], 3],
        bank_type = '4k',
        cctl_mode = 'access',
        cart_size = 16*1024,
        preselect_range = [0, 3, 4])

    # Atrax SDX 64K (type 48)
    create(cart_id = 48, description = 'Type 48: Atrax SDX 64K',
        control = lambda bank_id: None if (bank_id & 0xF0) != 0xE0 else bank8k(None) if (bank_id & 8) else bank8k(~bank_id & 7),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 64*1024,
        cctl_valid_range = (0xE0, 0xF0),
        permute = permute_atrax_sdx)

    # Atrax SDX 128K (type 49)
    create(cart_id = 49, description = 'Type 49: Atrax SDX 128K',
        control = lambda bank_id: None if (bank_id & 0xE0) != 0xE0 else bank8k(None) if (bank_id & 8) else bank8k((~bank_id & 7) + ((~bank_id >> 1) & 8)),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 128*1024,
        cctl_valid_range = (0xE0, 0x100),
        permute = permute_atrax_sdx)

    # Turbosoft 64K (type 50)
    create(cart_id = 50, description = 'Type 50: Turbosoft 64K',
        control = lambda bank_id: bank8k(None) if (bank_id & 16) else bank8k(bank_id & 7),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 64*1024)

    # Turbosoft 128K (type 51)
    create(cart_id = 51, description = 'Type 51: Turbosoft 128K',
        control = lambda bank_id: bank8k(None) if (bank_id & 16) else bank8k(bank_id & 15),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 128*1024)

    # Low bank 8K (type 53)
    # This is effectively a right slot cartridge implemented in the left slot. Currently
    # from an emulation standpoint this is indistinguishable.
    create(cart_id = 53, description = 'Type 53: Low bank 8K',
        control = lambda bank_id: bank8k8k(0, None),
        cctl_mode = 'access',
        cart_size = 8*1024,
        right_slot = True)

    # SIC 128K (type 54)
    create(cart_id = 54, description = 'Type 54: SIC! 128K',
        control = lambda bank_id: bank8k8k(bank_id & 7 if bank_id & 0x20 else None, None if bank_id & 0x40 else bank_id & 7),
        bank_type = '16k',
        cctl_mode = 'data',
        cart_size = 128*1024,
        cctl_valid_range = (0, 0x20))

    # SIC 256K (type 55)
    create(cart_id = 55, description = 'Type 55: SIC! 256K',
        control = lambda bank_id: bank8k8k(bank_id & 15 if bank_id & 0x20 else None, None if bank_id & 0x40 else bank_id & 15),
        bank_type = '16k',
        cctl_mode = 'data',
        cart_size = 256*1024,
        cctl_valid_range = (0, 0x20))

    # SIC 512K (type 56)
    create(cart_id = 56, description = 'Type 56: SIC! 512K',
        control = lambda bank_id: bank8k8k(bank_id & 31 if bank_id & 0x20 else None, None if bank_id & 0x40 else bank_id & 31),
        bank_type = '16k',
        cctl_mode = 'data',
        cart_size = 512*1024,
        cctl_valid_range = (0, 0x20))

    # 4K (type 58)
    create(cart_id = 58, description = 'Type 58: 4K',
        control = lambda bank_id: [None, None, NOT_RAM, 0],
        bank_type = '4k',
        cctl_mode = 'access',
        cart_size = 4*1024)

    # Right slot 4K (type 59)
    create(cart_id = 59, description = 'Type 59: Right slot 4K',
        control = lambda bank_id: [ NOT_RAM, 0, None, None ],
        bank_type = '4k',
        cctl_mode = 'access',
        cart_size = 4*1024,
        right_slot = True)

    # MegaMax 2M (type 61)
    create(cart_id = 61, description = 'Type 61: MegaMax 2M',
        control = lambda bank_id: bank16k(None) if bank_id >= 128 else bank16k(bank_id),
        bank_type = '16k',
        cctl_mode = 'access',
        cart_size = 2*1024*1024)

    # MegaCart 4M (3) (type 63)
    create(cart_id = 63, description = 'Type 63: MegaCart 4M (3)',
        control = lambda bank_id: bank16k(None) if bank_id == 255 else bank16k(bank_id),
        bank_type = '16k',
        cctl_mode = 'data',
        cart_size = 255*16384,
        cctl_valid_range = (0, 0x20))

    # XEGS 64K Alt (type 67)
    create(cart_id = 67, description = 'Type 67: XEGS 64K Alt',
        control = lambda bank_id: bank8k8k(bank_id & 7, 7) if bank_id & 8 else bank8k8k(NOT_RAM, 7),
        bank_type = '8k',
        cart_size = 64*1024,
        cctl_mode = 'data')

    # Atrax 128K Raw (type 68)
    create(cart_id = 68, description = 'Type 68: Atrax 128K Raw',
        control = lambda bank_id: bank8k(None) if bank_id >= 128 else bank8k(bank_id & 15),
        bank_type = '8k',
        cctl_mode = 'data',
        cart_size = 128*1024,
        permute = permute_atrax_128k)

    # AtariMax 8Mbit (bank 0) (type 75)
    create(cart_id = 75, description = 'Type 75: AtariMax 1M / 8Mbit (bank 0)',
        control = lambda bank_id: bank8k(bank_id) if bank_id < 128 else bank8k(None),
        cctl_mode = 'access',
        cart_size = 1024*1024)

    # Williams 16K (type 76)
    create(cart_id = 76, description = 'Type 76: Williams 16K',
        control = lambda bank_id: bank8k(None) if (bank_id & 8) else bank8k(bank_id & 1),
        bank_type = '8k',
        cctl_mode = 'access',
        cart_size = 16*1024)

    # MDDOS (type 81)
    create(cart_id = 81, description = 'Type 81: MDDOS',
        control = lambda bank_id: [None, None, [((~bank_id >> 2)&12)+1, ((~bank_id >> 2)&12)+3, 3, 3, 3, 3, 3, 3, None, ((~bank_id >> 2)&12)+2][bank_id & 9], None if (bank_id & 9) == 8 else (~bank_id >> 2) & 12],
        bank_type = '4k',
        cctl_mode = 'access',
        cart_size = 64*1024)

    # XE Multicart 8K-1M (types 86-93)
    for bank_bits in range(0,8):
        bank_mask = (1 << bank_bits) - 1
        create(cart_id = 86+bank_bits, description = 'Type {}: XE Multicart {}K'.format(86+bank_bits, 8 << bank_bits),
            control = lambda bank_id: bank8k8k(bank_id & bank_mask & 0x7E if bank_id & 0x80 else None, bank_id & bank_mask),
            bank_type = '8k',
            cctl_mode = 'data',
            cart_size = 8*1024 << bank_bits)

    # J(atari)Cart 8K-1M (types 104-111)
    for bank_bits in range(0,8):
        bank_mask = (1 << bank_bits) - 1

        # special case the 512K cart as a 1024K cart with one empty socket
        if bank_bits == 6:
            control = lambda bank_id: bank8k(None if bank_id & 0x80 else NOT_RAM if bank_id & 0x40 else bank_id & bank_mask)
        else:
            control = lambda bank_id: bank8k(None if bank_id & 0x80 else bank_id & bank_mask)

        create(cart_id = 104+bank_bits, description = 'Type {}: J(atari)Cart {}K'.format(104+bank_bits, 8 << bank_bits),
            control = control,
            bank_type = '8k',
            cctl_mode = 'access',
            cart_size = 8*1024 << bank_bits)

    # DCart (type 112)
    create(cart_id = 112, description = 'Type 112: DCart',
        control = lambda bank_id: bank8k(bank_id & 0x3f) if bank_id < 128 else bank8k(None),
        cctl_mode = 'write',
        cart_size = 512*1024)

#===============================================================================

if __name__ == '__main__':
    run()
