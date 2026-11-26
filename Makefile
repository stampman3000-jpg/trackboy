CC ?= cc
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror

.PHONY: test host-test bench-relationships clean
test: build/test_tracker build/test_devices build/test_mpc_ext build/test_port_identity build/test_relationship_math build/test_relationship_rules build/test_relationship_runtime
	./build/test_tracker
	./build/test_devices
	./build/test_mpc_ext
	./build/test_port_identity
	./build/test_relationship_math
	./build/test_relationship_rules
	./build/test_relationship_runtime

build/test_tracker: src/tracker.c src/state.c src/relationship_rules.c src/relationship_runtime.c src/relationship_math.c src/relationship_rules.h src/relationship_runtime.h src/relationship_math.h src/tracker.h tests/test_tracker.c
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc src/tracker.c src/state.c src/relationship_rules.c src/relationship_runtime.c src/relationship_math.c tests/test_tracker.c -lm -o $@

build/test_devices: src/midi_devices.c src/midi_devices.h tests/test_devices.c tests/fixtures/midi-devices.txt
	mkdir -p build
	$(CC) $(CFLAGS) -DTB_TEST -Isrc src/midi_devices.c tests/test_devices.c -pthread -o $@

build/test_mpc_ext: src/mpc_ext_client.c src/mpc_ext_client.h tests/test_mpc_ext.c
	mkdir -p build
	$(CC) $(CFLAGS) -DTB_TEST -Isrc src/mpc_ext_client.c tests/test_mpc_ext.c -lm -pthread -o $@

build/test_port_identity: src/port_identity.c src/port_identity.h tests/test_port_identity.c
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc src/port_identity.c tests/test_port_identity.c -o $@

build/test_relationship_math: src/relationship_math.c src/relationship_math.h src/tracker.c src/state.c src/relationship_rules.c src/relationship_runtime.c src/relationship_runtime.h src/relationship_rules.h src/tracker.h tests/test_relationship_math.c
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc src/relationship_math.c src/tracker.c src/state.c src/relationship_rules.c src/relationship_runtime.c tests/test_relationship_math.c -lm -o $@

build/test_relationship_rules: src/relationship_rules.c src/relationship_rules.h tests/test_relationship_rules.c
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc src/relationship_rules.c tests/test_relationship_rules.c -o $@

build/test_relationship_runtime: src/relationship_runtime.c src/relationship_runtime.h src/relationship_math.c src/relationship_math.h src/relationship_rules.c src/relationship_rules.h src/tracker.c src/state.c src/tracker.h tests/test_relationship_runtime.c
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc src/relationship_runtime.c src/relationship_math.c src/relationship_rules.c src/tracker.c src/state.c tests/test_relationship_runtime.c -lm -o $@

host-test:
	./tests/host-test.sh

bench-relationships:
	mkdir -p build
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc src/tracker.c src/state.c src/relationship_rules.c src/relationship_runtime.c src/relationship_math.c tests/bench_relationships.c -lm -o build/bench_relationships
	./build/bench_relationships

clean:
	rm -rf build mpc/build
