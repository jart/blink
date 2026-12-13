#!/usr/bin/env python3

# tool for auditing octal codes in strace.h

FUNCS = (
    ('IS_INT', lambda c:    (0o000 == (0o200 & (c))), '(0000 == (0200 & (c)))'),
    ('IS_I32', lambda c:    (0o000 == (0o300 & (c))), '(0000 == (0300 & (c)))'),
    ('IS_I64', lambda c:    (0o100 == (0o300 & (c))), '(0100 == (0300 & (c)))'),
    ('IS_MEM', lambda c:    (0o200 == (0o200 & (c))), '(0200 == (0200 & (c)))'),
    ('IS_MEM_I', lambda c:  (0o200 == (0o340 & (c))), '(0200 == (0340 & (c)))'),
    ('IS_MEM_O', lambda c:  (0o300 == (0o340 & (c))), '(0300 == (0340 & (c)))'),
    ('IS_MEM_IO', lambda c: (0o360 == (0o340 & (c))), '(0360 == (0340 & (c)))'),
    ('IS_BUF', lambda c:    (0o200 == (0o277 & (c))), '(0200 == (0277 & (c)))'),
    ('IS_TIME', lambda c:   (0o202 == (0o237 & (c))), '(0202 == (0237 & (c)))'),
    ('IS_HAND', lambda c:   (0o203 == (0o277 & (c))), '(0203 == (0277 & (c)))'),
    ('IS_ADDR', lambda c:   (0o210 == (0o277 & (c))), '(0210 == (0277 & (c)))'),
    ('IS_IOVEC', lambda c:  (0o212 == (0o277 & (c))), '(0212 == (0277 & (c)))'),
    ('IS_SIGSET', lambda c: (0o204 == (0o277 & (c))), '(0204 == (0277 & (c)))'),
)

THINGS = (
('PAD',            0o00),
('I32',            0o01),
('I32_FD',         0o02),
('I32_DIRFD',      0o03),
('I32_OCTAL',      0o04),
('I32_OFLAGS',     0o05),
('I32_WHENCE',     0o06),
('I32_ATFLAGS',    0o07),
('I32_PROT',       0o10),
('I32_MAPFLAGS',   0o11),
('I32_MSFLAGS',    0o12),
('I32_SIG',        0o13),
('I32_RENFLAGS',   0o14),
('I32_CLONEFLAGS', 0o15),
('I32_CLOCK',      0o16),
('I32_WAITFLAGS',  0o17),
('I32_FAMILY',     0o20),
('I32_SOCKTYPE',   0o21),
('I32_SOCKFLAGS',  0o22),
('I32_SIGHOW',     0o23),
('I32_ACCMODE',    0o24),
('I32_RESOURCE',   0o25),
('I64',            0o100),
('I64_HEX',        0o101),
('I_BUF',          0o200),
('I_STR',          0o201),
('I_TIME',         0o202),
('I_HAND',         0o203),
('I_SIGSET',       0o204),
('I_ADDR',         0o210),
('I_IOVEC',        0o212),
('I_RLIMIT',       0o213),
('O_BUF',          0o300),
('O_STAT',         0o301),
('O_TIME',         0o302),
('O_HAND',         0o303),
('O_SIGSET',       0o304),
('O_PFDS',         0o306),
('O_WSTATUS',      0o307),
('O_ADDR',         0o310),
('O_TIME2',        0o311),
('O_IOVEC',        0o312),
('O_RLIMIT',       0o313),
('O_I32',          0o314),
('IO_POLL',        0o340),
('IO_TIME',        0o342),
('IO_TIMEV',       0o343),
('IO_FDSET',       0o344),
('WAT_IOCTL',      0o375),
('WAT_FCNTL',      0o376),
('WAT_PSELECT',    0o377),
)

for fname, func, code in FUNCS:
    matches = []
    for tname, octal in THINGS:
        if func(octal):
            matches.append(tname)
    print()
    print('// %s' % (', '.join(matches)))
    print('#define %s(c) %s' % (fname, code))
