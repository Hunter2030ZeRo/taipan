"""Compare a shared build of runtime/src/integer.c with Python integer arithmetic."""
import ctypes
import random
import struct
import sys

library = ctypes.CDLL(sys.argv[1])
divide = library.__taipan_int_true_divide
divide.argtypes = [ctypes.c_int64, ctypes.c_int64, ctypes.c_uint64]
divide.restype = ctypes.c_double
floor = library.__taipan_int_floor
floor.argtypes = [ctypes.c_int64, ctypes.c_int64, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint64]
floor.restype = ctypes.c_int64

generator = random.Random(2030)
edges = [-2**63, -2**63 + 1, -2**53 - 1, -2**53, -7, -3, -1, 0, 1, 2, 3, 7,
         2**53 - 1, 2**53, 2**53 + 1, 2**63 - 2, 2**63 - 1]
cases = [(a, b, 64) for a in edges for b in edges if b]
cases += [(generator.randrange(-2**63, 2**63), generator.randrange(1, 2**63) * generator.choice([-1, 1]), 64)
          for _ in range(30000)]
cases += [(generator.randrange(-2**31, 2**31), generator.randrange(1, 2**31) * generator.choice([-1, 1]), 32)
          for _ in range(5000)]
cases += [(generator.randrange(2**32), generator.randrange(1, 2**32), 32) for _ in range(5000)]
for a, b, width in cases:
    actual = divide(a, b, 0)
    assert struct.pack('>d', actual) == struct.pack('>d', a / b), (a, b, actual.hex(), (a / b).hex())
    expected = a // b
    if -(2**(width - 1)) <= expected < 2**width and not (a == -(2**(width - 1)) and b == -1):
        assert floor(a, b, width, 0, 0) == expected, (a, b, width)
    assert floor(a, b, width, 1, 0) == a % b, (a, b, width)
ratio = library.__taipan_int_ratio
ratio.argtypes = [ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint64]
ratio.restype = ctypes.c_double
calculate = library.__taipan_int_binary
calculate.argtypes = [ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint64]
calculate.restype = ctypes.c_uint64
extended = 0
for width in (8, 16, 32, 64):
    for signed in (False, True):
        low, high = (-(2**(width-1)), 2**(width-1)-1) if signed else (0, 2**width-1)
        values = sorted({low, low+1, -1 if signed else 1, 0, 1, 2, 3, high-1, high})
        pairs = [(a, b) for a in values for b in values if b]
        pairs += [(generator.randrange(low, high+1), generator.choice([x for x in values if x])) for _ in range(1000)]
        if width == 64 and not signed:
            pairs += [(generator.randrange(2**64), generator.randrange(1, 2**64)) for _ in range(30000)]
        mask = 2**width - 1
        for a, b in pairs:
            extended += 1
            actual = ratio(a & mask, b & mask, width, signed, 0)
            assert struct.pack('>d', actual) == struct.pack('>d', a / b), (width, signed, a, b, actual.hex(), (a / b).hex())
            if low <= a // b <= high:
                assert calculate(a & mask, b & mask, width, signed, 4, 0) == ((a // b) & mask)
            assert calculate(a & mask, b & mask, width, signed, 5, 0) == ((a % b) & mask)
print(f'Python integer differential passed: {len(cases) + extended} operand pairs across all widths')
