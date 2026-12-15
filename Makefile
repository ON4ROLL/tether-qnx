# Tether build.
#   make            build the QNX 8.0 binaries with qcc (run `source ~/qnx800/qnxsdp-env.sh` first)
#   make test       build and run the host unit tests with the host gcc (no QNX needed)
#   make sim         build the host replay tool for tuning detector thresholds
#   make synth      generate a synthetic recording (no download needed)
#   make clean
#
# Target: QNX SDP 8.0, x86_64 (QEMU). For aarch64 use: make QNX_ARCH=aarch64le

QNX_ARCH ?= x86_64
QCC      ?= qcc -Vgcc_nto$(QNX_ARCH)
CFLAGS   ?= -O2 -g -Wall -Wextra -std=gnu11
OUT      := build/$(QNX_ARCH)

COMMON := common/rules.c common/features.c common/trust.c common/telem.c common/seal.c
HDRS   := $(wildcard common/*.h)
BINS   := $(OUT)/eeg $(OUT)/stim $(OUT)/guardian $(OUT)/detector $(OUT)/supervisor

all: $(BINS)

$(OUT)/%: src/%.c $(COMMON) $(HDRS)
	@mkdir -p $(OUT)
	$(QCC) $(CFLAGS) -o $@ $< $(COMMON) -lsocket -lm

# Only the untrusted detector carries the learned model.
$(OUT)/detector: COMMON += common/ml.c
$(OUT)/detector: common/ml.c $(wildcard common/ml_weights_*.h)

test: build/host/test_rules
	./build/host/test_rules

build/host/test_rules: tests/test_rules.c tests/synth.h common/rules.c common/features.c common/trust.c common/seal.c $(HDRS)
	@mkdir -p build/host
	$(CC) -std=c11 -D_DEFAULT_SOURCE -O2 -Wall -Wextra -o $@ tests/test_rules.c common/rules.c common/features.c common/trust.c common/seal.c -lm

sim: build/host/sim_host

build/host/sim_host: tests/sim_host.c common/rules.c common/features.c $(HDRS)
	@mkdir -p build/host
	$(CC) -std=c11 -D_DEFAULT_SOURCE -O2 -Wall -Wextra -o $@ tests/sim_host.c common/rules.c common/features.c -lm

synth:
	python3 tools/make_synth.py data/synth.teeg

clean:
	rm -rf build

.PHONY: all test sim synth clean
