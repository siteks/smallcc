CFLAGS=-std=c11 -g -Wall -Wextra

SRCS = smallcc.c tokeniser.c parser.c types.c preprocess.c \
       target.c const.c lower.c ssa.c braun.c dom.c oos.c opt.c legalize.c alloc.c emit.c irsim.c verify.c
HDRS = $(wildcard *.h) cpu4/fpu_model.h cpu4/fpu_roms.h isatool/isa_types.h

smallcc: $(SRCS) $(HDRS) .isa-stamp
	$(CC) $(CFLAGS) -o smallcc $(SRCS) -lm
ISA_DEFS  = $(wildcard */isa.py)
ISA_TOOLS = isatool/gen.py isatool/model.py isatool/sem.py
ISA_GEN   = isatool/arches.h $(ISA_DEFS:isa.py=isa_table_c.h) $(ISA_DEFS:isa.py=exec_gen.h) $(ISA_DEFS:isa.py=exec_gen.py)

ISA_HDRS  = $(filter-out %/isa_table_c.h %/exec_gen.h,$(wildcard $(ISA_DEFS:isa.py=*.h)))

sim_c: sim_c.c $(ISA_HDRS) isatool/isa_types.h isatool/exec_common.h .isa-stamp
	$(CC) $(CFLAGS) -O2 -o sim_c sim_c.c -lm

# Every generated ISA file (tables, both executors, encoding docs) for every
# <arch>/isa.py; `make isa ARCH=cpu5` regenerates one ISA.
isa:
	python3 isatool/gen.py $(if $(ARCH),--arch $(ARCH))
	@touch .isa-stamp

isa-check:
	python3 isatool/gen.py --check

.isa-stamp: $(ISA_DEFS) $(ISA_TOOLS)
	python3 isatool/gen.py
	@touch .isa-stamp

# The corpus under pytest. ARCHES picks the ISAs; test_v and test_p are the
# same run verbose or in parallel (pytest-xdist), and likewise for irsim.
ARCHES = cpu4,cpu5
PYTEST = python3 -m pytest tests/cases/

test: smallcc sim_c isa-check rig-quick
	$(PYTEST) -q --arch $(ARCHES)
	$(PYTEST) -q --irsim

test_v: smallcc sim_c
	$(PYTEST) -v --arch $(ARCHES)

test_p: smallcc sim_c
	$(PYTEST) -n auto -q --arch $(ARCHES)

test_irsim: smallcc
	$(PYTEST) -q --irsim

test_irsim_v: smallcc
	$(PYTEST) -v --irsim

test_irsim_p: smallcc
	$(PYTEST) -n auto -q --irsim

fuzz: smallcc sim_c
	python3 tools/fuzz.py -n 200

clean:
	rm -f smallcc sim_c *.o *~ tmp* _tmp*.c *.lst error.log
	rm -rf .pytest_cache .isa-stamp isatool/arches.h *.dSYM
	find . -name __pycache__ -type d -prune -exec rm -rf {} +

help:
	@echo "Build"
	@echo "  smallcc    Build the compiler"
	@echo "  sim_c      Build the C simulator"
	@echo ""
	@echo "Test"
	@echo "  test          Everything: the corpus on sim_c (ARCHES=$(ARCHES)) and on the IR"
	@echo "                interpreter, isa-check and rig-quick"
	@echo "  test_v        The corpus on sim_c, verbose"
	@echo "  test_p        The corpus on sim_c, in parallel (pytest-xdist)"
	@echo "  test_irsim    The corpus via -runoos and -runirc"
	@echo "  test_irsim_v  Same, verbose"
	@echo "  test_irsim_p  Same, parallel"
	@echo "  rig-quick     100 random instruction programs, sim_c vs the Python simulator (part of test)"
	@echo "  rig           1000 random programs with a fresh seed; rig-long: 10000, failures kept"
	@echo "  isa-check     Fail if any file generated from an <arch>/isa.py is stale (part of test)"
	@echo "  fuzz          200 random C programs through four oracles (tools/fuzz.py)"
	@echo ""
	@echo "ISA"
	@echo "  isa        Regenerate tables, executors and docs from every <arch>/isa.py (ARCH=name for one)"
	@echo ""
	@echo "Misc"
	@echo "  clean      Remove compiler, simulator, and temp files"

.PHONY: isa isa-check rig rig-quick rig-long fuzz test test_v test_p test_irsim test_irsim_v test_irsim_p clean help

# Random instruction generator: constrained-random programs run in lockstep on
# sim_c and the Python simulator (isatool/pysim.py), whose executors are both
# generated from each <arch>/isa.py's SEMANTICS.
rig-quick: sim_c
	python3 tools/rig.py -n 100 -len 300 -seed 1
	@for a in $(filter-out cpu4,$(ISA_DEFS:/isa.py=)); do python3 tools/rig.py --arch $$a -n 30 -len 300 -seed 1 || exit 1; done
rig: sim_c
	python3 tools/rig.py -n 1000 -len 400 -seed $$(date +%s)
rig-long: sim_c
	python3 tools/rig.py -n 10000 -len 400 -seed $$(date +%s) --keep rig_failures
