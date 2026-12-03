# smallcc - a simple c compiler

Originally started as a hobby compiler because I wanted something retargettable to play with FPGA CPUs. There seems to
be a bit of a gap. Got quite a long way then abandoned due to lack of time. Now revived and mostly completed with
Claude Code.

## Features

Mostly C89, with some C99.

Deliberate deviations from C89 standard:
* No support for K&R style declarations
* No support for implicit functions and returns
* No support for struct bitfields
* C99 style declarations can occur anywhere in block
* C99 style comments allowed
* C99 for-init allowed

Translation units supported, linkage in memory, no object files. Very basic preprocessor functionality.

Targets two custom 32-bit register machines with a 16-bit code/stack address space: **CPU4** (8 registers, the
default) and the **CPU5** draft (16 registers), selected with `-arch`. Each ISA is defined by one data file
(`cpu4/isa.py`, `cpu5/isa.py`) from which the assemblers, both simulators and the encoding docs are generated
(`isatool/`). `sim_c` is the assembler and reference simulator.

## Compile and test

```
# Build the compiler and the simulator, run the tests
make smallcc sim_c
make test

# Compile and run hello world
$ ./smallcc -o hello.s tests/cases/stdlib/hello.c
$ ./sim_c hello.s
Hello world
r0:00000000 r1:00000000 r2:0000effc r3:00000000 r4:00000000 r5:00000000 r6:00000000 r7:00000000 sp:f000 bp:0000 lr:0056 pc:001b H:1 cycles:354

# The same for CPU5
$ ./smallcc -arch cpu5 -o hello.s tests/cases/stdlib/hello.c
$ ./sim_c -arch cpu5 hello.s
```

`make help` lists the other targets; `./smallcc -h` and `./sim_c -h` list the options.

## Documentation

- [docs/README.md](docs/README.md) — Documentation index and architecture overview
- [CLAUDE.md](CLAUDE.md) — Build/test commands and quick reference for developers
  
