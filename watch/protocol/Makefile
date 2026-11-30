# make check: the tests with sanitizers. make fuzz: the fuzzer (clang), FUZZ_SECONDS long.
CFLAGS ?= -O1 -g
WARN = -std=c11 -Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all
BUILD ?= build
FUZZ_SECONDS ?= 60
VECTORS = ../../test/vectors/vectors.json
SRC = wm_cbor.c wm_frame.c wm_stream.c
DEPS = $(SRC) wm_cbor.h wm_frame.h wm_stream.h

check: $(BUILD)/test
	$(BUILD)/test

$(BUILD)/cases.h: test/make-cases.py $(VECTORS)
	mkdir -p $(BUILD)
	python3 test/make-cases.py $(VECTORS) > $@

$(BUILD)/test: test/test.c $(BUILD)/cases.h $(DEPS)
	$(CC) $(WARN) $(CFLAGS) $(SAN) -I$(BUILD) -o $@ test/test.c $(SRC)

$(BUILD)/fuzz: test/fuzz.c $(DEPS)
	mkdir -p $(BUILD)
	clang $(WARN) -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -o $@ test/fuzz.c $(SRC)

fuzz: $(BUILD)/fuzz
	python3 test/make-corpus.py $(VECTORS) $(BUILD)/corpus
	$(BUILD)/fuzz -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -print_final_stats=1 $(BUILD)/corpus

.PHONY: check fuzz
